/*
 * episel1.h - the CAMPAIGN LOBBY of the Campaign page. Pure C, no Windows and no game dependencies: menu.c (glue) and tests/test_episel1.c use the same code; the drawing is overlay.c's
 * (draw_campaign: any l1_view with camp = 1).
 *
 * History: rel034 added a small "Episode Select" screen (the tester's idea in issue #3); rel035 added "Change Places" to it; rel036 (the owner's request of 2026-12-14, after the tester's
 * mockup lobby_mock.jpg of the Raid lobby) joins everything on ONE screen in the Raid lobby's style: a menu on the left, the episode card and the two player portraits on the right.
 *
 *   Episode Select   < Off | Episode 1 - Into the Depths | ... | Episode 12 - The Queen Is Dead >   (left / right on the row; the card shows the episode's picture and name)
 *   Equipment        < default (New Game) | the co-op save (Continue) | a save slot (Load Game) | a cleared save (New Game+) >   (only the stock rows the Campaign page has now)
 *   Select Outfit    the stock row of the Campaign page (the glue presses it and comes back to this screen when its page is closed)
 *   Co-Op Play       the co-op settings page (split screen, layout, gamepads, network; the glue opens it and comes back)
 *   Ready            starts (Done while the episode is Off)
 *   Y (or the key Y) Switch character: player 1 and player 2 exchange their characters (the lobby's role setting; final once a network session runs)
 * Ready does not start anything itself. The glue arms the section id (eps_section) for the start code of the game and presses the STOCK row that belongs to the equipment value; the
 * game's own pages then ask the rest (the save slot of Load Game / New Game+, the equipment carry-over question, the DIFFICULTY page of New Game / New Game+).
 * Only while co-op is on (split screen armed or a network link): the solo save is never written (coopsave1.h). A network guest sees the screen read-only (the host chooses, the
 * guest follows the host's story start).
 */
#ifndef EPISEL1_H
#define EPISEL1_H

#include <stdio.h>
#include <string.h>

#include "lobby1.h"
#include "secids1.h"

#define EPS_EPISODES 12
enum { EPS_EQ_NEW = 0, EPS_EQ_CONT, EPS_EQ_LOAD, EPS_EQ_PLUS, EPS_EQ_N };   /* the stock rows New Game, Continue, Load Game, New Game+ */
#define EPS_AV_OUTFIT (1u << 8)    /* in `avail`: the Campaign page has the Select Outfit row */
enum { EPS_ROW_EPISODE = 0, EPS_ROW_EQUIP, EPS_ROW_OUTFIT, EPS_ROW_COOP, EPS_ROW_START, EPS_ROWS };
enum { EPS_REQ_NONE = 0, EPS_REQ_CLOSE, EPS_REQ_START, EPS_REQ_OUTFIT, EPS_REQ_COOP };
enum { EPS_BLOCK_NONE = 0, EPS_BLOCK_COOP, EPS_BLOCK_GUEST };   /* Co-Op Play is off / a network guest */

typedef struct {
    int lang;
    int ep;          /* 0 = Off, 1..12 */
    int eq;          /* EPS_EQ_*, always one of `avail` */
    int sel;         /* the row under the cursor */
    int block;       /* EPS_BLOCK_* */
    int request;     /* EPS_REQ_*, taken once */
    int pads;        /* gamepads connected (the legend shows A / B / Y buttons) */
    unsigned avail;  /* bit mask of EPS_EQ_* (the stock rows of the Campaign page right now; New Game is always there) and EPS_AV_OUTFIT */
    int role;        /* what player 1 plays, L1_LEAD / L1_PARTNER (the lobby's setting) */
    int role_lock;   /* 1 = the roles are final (a network session is running: they were fixed at its start): shown, not changeable */
    int role_changed;/* the player switched the characters on this screen (the glue writes it into the settings when the screen closes) */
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

/* the pictures: tiles of the game's own atlas id_bhr\02_icon\tex_HD\thumb_ID.tex (title.arc), the Raid lobby's stage pictures (5 per row, 192 x 108, tile n at column n % 5, row n / 5) and
 * the portraits (13 per row from y 844, 76 x 88). The pairing of an episode with a picture is by place and mood (Episode 11 = the monster, as in the tester's mockup); a portrait is the
 * person's first costume. Persons without a verified portrait show the atlas's "?" tile. */
#define EPS_TILE_QUESTION 25   /* the portrait atlas's "?" tile (the second row, column 12) */
static inline int eps_ep_tile(int ep)
{
    static const int t[EPS_EPISODES + 1] = {29, 4, 2, 1, 8, 5, 9, 7, 6, 15, 20, 23, 28};   /* Off: the atlas's "?" picture (tile 29) */
    return ep >= 0 && ep <= EPS_EPISODES ? t[ep] : -1;
}
/* person (lobby1.c: 0 Jill 1 Chris 2 Parker 3 Keith 4 Jessica 5 Quint 6 Raymond 7 Hunk) -> portrait tile (0..25) */
static inline int eps_face_tile(int person)
{
    switch (person) {
    case 0: return 0;    /* Jill */
    case 1: return 6;    /* Chris */
    case 2: return 3;    /* Parker */
    case 4: return 9;    /* Jessica */
    case 7: return 23;   /* Hunk */
    default: return EPS_TILE_QUESTION;   /* Keith, Quint, Raymond: not matched with a portrait of the atlas */
    }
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
    e->sel = EPS_ROW_START;   /* like the Raid lobby: the cursor waits on Ready */
    e->pads = pads;
}

/* the role of player 1 now and whether it may be changed (call after eps_open) */
static inline void eps_set_role(eps_t *e, int role, int lock)
{
    e->role = role == L1_PARTNER ? L1_PARTNER : L1_LEAD;
    e->role_lock = lock != 0;
    e->role_changed = 0;
}

/* the persons (lobby1.c: 0 Jill 1 Chris 2 Parker 3 Keith 4 Jessica 5 Quint) of the episode's first part, -1 / -1 for Off (the save decides) */
static inline void eps_pair(int ep, int *lead, int *partner)
{
    *lead = *partner = -1;
    if (ep >= 1 && ep <= EPS_EPISODES) sec_pair(eps_section(ep), lead, partner);
}

/* the next cursor row in a direction (wraps) */
static inline int eps_row_move(int sel, int dir) { return (sel + (dir < 0 ? EPS_ROWS - 1 : 1)) % EPS_ROWS; }

/* the stock rows changed while the screen is open (a page rebuilt): keep the value when it still exists */
static inline void eps_set_avail(eps_t *e, unsigned avail)
{
    e->avail = avail | (1u << EPS_EQ_NEW);
    if (!(e->avail & (1u << e->eq))) e->eq = EPS_EQ_NEW;
}

/* the outfit row is usable when the Campaign page has the row */
static inline int eps_outfit_ok(const eps_t *e) { return (e->avail & EPS_AV_OUTFIT) != 0; }

static inline void eps_step(eps_t *e, int dir)
{
    if (e->block == EPS_BLOCK_GUEST) return;   /* read-only for a guest */
    if (e->sel == EPS_ROW_EPISODE) e->ep = (e->ep + (dir < 0 ? EPS_EPISODES : 1)) % (EPS_EPISODES + 1);
    else if (e->sel == EPS_ROW_EQUIP && e->ep > 0) e->eq = eps_next_eq(e, dir);
}

/* Y: the two players exchange their characters (two values: either direction) */
static inline void eps_switch(eps_t *e)
{
    if (e->block == EPS_BLOCK_GUEST || e->role_lock) return;
    e->role = e->role == L1_PARTNER ? L1_LEAD : L1_PARTNER;
    e->role_changed = !e->role_changed;
}

static inline void eps_press_ok(eps_t *e)
{
    switch (e->sel) {
    case EPS_ROW_EPISODE:
    case EPS_ROW_EQUIP:
        eps_step(e, 1);   /* A on a value row goes to the next value (the Raid lobby has no sub list either) */
        break;
    case EPS_ROW_OUTFIT:
        if (eps_outfit_ok(e)) e->request = EPS_REQ_OUTFIT;
        break;
    case EPS_ROW_COOP:
        e->request = EPS_REQ_COOP;
        break;
    case EPS_ROW_START:
        if (e->ep == 0) e->request = EPS_REQ_START;   /* "Done": the glue switches an armed episode off and closes */
        else if (e->block == EPS_BLOCK_NONE) e->request = EPS_REQ_START;
        /* blocked: nothing (the status line says why) */
        break;
    default: break;
    }
}

static inline void eps_event(eps_t *e, const l1_event *ev)
{
    switch (ev->kind) {
    case L1E_UP: e->sel = eps_row_move(e->sel, -1); break;
    case L1E_DOWN: e->sel = eps_row_move(e->sel, 1); break;
    case L1E_LEFT: eps_step(e, -1); break;
    case L1E_RIGHT: eps_step(e, 1); break;
    case L1E_OK: eps_press_ok(e); break;
    case L1E_BACK: e->request = EPS_REQ_CLOSE; break;
    case L1E_SWITCH: eps_switch(e); break;
    case L1E_CHAR:
        if (ev->ch == 'y' || ev->ch == 'Y') eps_switch(e);   /* the keyboard's Y, as the legend says */
        break;
    case L1E_HOVER:
        if (ev->row >= 0 && ev->row < EPS_ROWS) e->sel = ev->row;
        break;
    case L1E_CLICK:
        if (ev->row >= 0 && ev->row < EPS_ROWS) {
            e->sel = ev->row;
            eps_press_ok(e);   /* a click does what A does on that row */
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
    v->camp = 1;
    snprintf(v->title, sizeof v->title, "%s", l1_text(L1T_CL_TITLE, lang));
    snprintf(v->subtitle, sizeof v->subtitle, "%s", l1_text(L1T_EPS_SUBTITLE, lang));
    l1_row *r = v->rows;
    int ro = e->block == EPS_BLOCK_GUEST;
    /* the menu: the labels only (the values are on the card) */
    snprintf(r[EPS_ROW_EPISODE].label, sizeof r[0].label, "%s", l1_text(L1T_EPS_ROW_LABEL, lang));
    r[EPS_ROW_EPISODE].kind = ro ? L1V_INFO : L1V_NORMAL;
    r[EPS_ROW_EPISODE].action = 1;
    snprintf(r[EPS_ROW_EQUIP].label, sizeof r[0].label, "%s", l1_text(L1T_EPS_EQUIP, lang));
    r[EPS_ROW_EQUIP].kind = e->ep == 0 ? L1V_GREY : ro ? L1V_INFO : L1V_NORMAL;
    r[EPS_ROW_EQUIP].action = 2;
    snprintf(r[EPS_ROW_OUTFIT].label, sizeof r[0].label, "%s", l1_stock(L1K_OUTFIT));
    r[EPS_ROW_OUTFIT].kind = eps_outfit_ok(e) ? L1V_NORMAL : L1V_GREY;
    r[EPS_ROW_OUTFIT].action = 5;
    snprintf(r[EPS_ROW_COOP].label, sizeof r[0].label, "%s", l1_text(L1T_ROW_LABEL, lang));
    r[EPS_ROW_COOP].kind = L1V_NORMAL;
    r[EPS_ROW_COOP].action = 6;
    snprintf(r[EPS_ROW_START].label, sizeof r[0].label, "%s", e->ep == 0 ? l1_text(L1T_DONE, lang) : l1_stock(L1K_PARTNER_READY));
    r[EPS_ROW_START].kind = e->ep > 0 && e->block != EPS_BLOCK_NONE ? L1V_GREY : L1V_NORMAL;
    r[EPS_ROW_START].action = 3;
    v->nrows = EPS_ROWS;
    v->sel = e->sel;
    /* the episode card */
    v->ep_tile = eps_ep_tile(e->ep);
    if (e->ep == 0) {
        snprintf(v->ep_num, sizeof v->ep_num, "%s", l1_text(L1T_EPS_OFF, lang));
    } else {
        snprintf(v->ep_num, sizeof v->ep_num, "%s", l1_stock(L1K_EP01 + e->ep - 1));
        snprintf(v->ep_title, sizeof v->ep_title, "%s", l1_stock(L1K_EPT01 + e->ep - 1));
    }
    snprintf(v->eq_label, sizeof v->eq_label, "%s", l1_text(L1T_EPS_EQUIP, lang));
    if (e->ep == 0) snprintf(v->eq_text, sizeof v->eq_text, "-");
    else eps_equip_text(e, e->eq, v->eq_text, sizeof v->eq_text);
    {   /* who plays whom: the names are the game's own (the episode's first part), "lead character" / "partner" while the save decides */
        int pl, pp;
        eps_pair(e->ep, &pl, &pp);
        const char *ln = pl >= 0 ? l1_person_name(pl, lang) : NULL, *pn = pp >= 0 ? l1_person_name(pp, lang) : NULL;
        int pr = e->role == L1_PARTNER;   /* player 1 plays the partner */
        int p1 = pr ? pp : pl, p2 = pr ? pl : pp;
        if (ln && pn) {
            snprintf(v->pl_name[0], sizeof v->pl_name[0], "%s (%s)", pr ? pn : ln, l1_text(pr ? L1T_PARTNER : L1T_LEAD, lang));
            snprintf(v->pl_name[1], sizeof v->pl_name[1], "%s (%s)", pr ? ln : pn, l1_text(pr ? L1T_LEAD : L1T_PARTNER, lang));
        } else {
            snprintf(v->pl_name[0], sizeof v->pl_name[0], "%s", l1_text(pr ? L1T_PARTNER : L1T_LEAD, lang));
            snprintf(v->pl_name[1], sizeof v->pl_name[1], "%s", l1_text(pr ? L1T_LEAD : L1T_PARTNER, lang));
        }
        v->pl_tile[0] = p1 >= 0 ? eps_face_tile(p1) : EPS_TILE_QUESTION;
        v->pl_tile[1] = p2 >= 0 ? eps_face_tile(p2) : EPS_TILE_QUESTION;
        snprintf(v->pl_who[0], sizeof v->pl_who[0], "%s (%s)", l1_text(L1T_PLAYER1, lang), l1_text(L1T_CL_MAIN, lang));
        snprintf(v->pl_who[1], sizeof v->pl_who[1], "%s (%s)", l1_text(L1T_PLAYER2, lang), l1_text(L1T_CL_SECOND, lang));
    }
    /* the line under the card: what the row under the cursor does, then the equipment's story */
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
    switch (e->sel) {
    case EPS_ROW_EPISODE: snprintf(v->hint, sizeof v->hint, "%s", l1_text(L1T_CL_HELP_EP, lang)); break;
    case EPS_ROW_EQUIP: snprintf(v->hint, sizeof v->hint, "%s", l1_text(L1T_EPS_HINT, lang)); break;
    case EPS_ROW_OUTFIT: snprintf(v->hint, sizeof v->hint, "%s", l1_text(L1T_CL_HELP_OUTFIT, lang)); break;
    case EPS_ROW_COOP: snprintf(v->hint, sizeof v->hint, "%s", l1_text(L1T_CL_HELP_COOP, lang)); break;
    default: snprintf(v->hint, sizeof v->hint, "%s", l1_stock(L1K_STARTS)); break;
    }
    snprintf(v->leg_ok, sizeof v->leg_ok, "%s", l1_text(L1T_LEG_OK, lang));
    snprintf(v->leg_back, sizeof v->leg_back, "%s", l1_text(L1T_LEG_BACK, lang));
    if (e->block != EPS_BLOCK_GUEST && !e->role_lock) snprintf(v->leg_y, sizeof v->leg_y, "%s", l1_stock(L1K_SWITCH));
    v->pads = e->pads;
}

#endif
