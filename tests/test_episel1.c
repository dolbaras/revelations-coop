/* test_episel1.c - rel034: the Episode Select screen model (native/episel1.h): the section ids, the navigation and the values, the equipment values the Campaign page offers,
 * the blocks (Co-Op Play off, a network guest), the request, the texts in the 13 languages (no empty text, no placeholder left, the game's own episode names).
 * Build: see tests/build.sh. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "../native/episel1.h"

static int g_fail, g_ok;
#define CHECK(c) do { if (c) g_ok++; else { g_fail++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void ev(eps_t *e, int kind, int row)
{
    l1_event x = {kind, row, 0};
    eps_event(e, &x);
}

static int has(const char *s, const char *needle) { return s && strstr(s, needle) != NULL; }

int main(void)
{
    /* section ids: the first part of every episode, the scene id 0x91EESS00 */
    CHECK(eps_section(0) == 0);
    CHECK(eps_section(1) == 0x91010100u);
    CHECK(eps_section(5) == 0x91050100u);
    CHECK(eps_section(10) == 0x910A0100u);
    CHECK(eps_section(12) == 0x910C0100u);
    CHECK(eps_section(13) == 0 && eps_section(-1) == 0);
    /* stock row labels (menu.c CAMP_LABEL_*) */
    CHECK(eps_row_label(EPS_EQ_NEW) == 0x10 && eps_row_label(EPS_EQ_CONT) == 0x12 && eps_row_label(EPS_EQ_LOAD) == 0x13 && eps_row_label(EPS_EQ_PLUS) == 0x11);
    CHECK(eps_row_label(9) == 0);

    /* the page has New Game only (a co-op game without a co-op save): the equipment never leaves it */
    eps_t e;
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 0, 0, 0);
    CHECK(e.ep == 0 && e.eq == EPS_EQ_NEW && e.sel == EPS_ROW_EPISODE && e.avail == 1u);
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.ep == 1);
    ev(&e, L1E_LEFT, 0);
    CHECK(e.ep == 0);
    ev(&e, L1E_LEFT, 0);
    CHECK(e.ep == 12);   /* wraps backwards to Episode 12 */
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.ep == 0);
    for (int i = 0; i < 12; i++) ev(&e, L1E_RIGHT, 0);
    CHECK(e.ep == 12);
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_EQUIP);
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.eq == EPS_EQ_NEW);
    ev(&e, L1E_LEFT, 0);
    CHECK(e.eq == EPS_EQ_NEW);
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_P1);
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_START);   /* the information row (Player 2 plays) is skipped */
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_EPISODE);   /* wraps */
    ev(&e, L1E_UP, 0);
    CHECK(e.sel == EPS_ROW_START);
    ev(&e, L1E_UP, 0);
    CHECK(e.sel == EPS_ROW_P1);   /* and upwards */
    ev(&e, L1E_DOWN, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_NONE);
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_START && e.ep == 12);
    CHECK(eps_take_request(&e) == EPS_REQ_NONE);   /* once */
    ev(&e, L1E_BACK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_CLOSE);

    /* a page with Continue, Load Game and New Game+ as well */
    eps_open(&e, 0, (1u << EPS_EQ_CONT) | (1u << EPS_EQ_LOAD) | (1u << EPS_EQ_PLUS), EPS_BLOCK_NONE, 5, EPS_EQ_LOAD, 1);
    CHECK(e.ep == 5 && e.eq == EPS_EQ_LOAD && e.pads == 1);
    ev(&e, L1E_DOWN, 0);
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.eq == EPS_EQ_PLUS);
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.eq == EPS_EQ_NEW);   /* wraps through New Game */
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.eq == EPS_EQ_CONT);
    ev(&e, L1E_LEFT, 0);
    CHECK(e.eq == EPS_EQ_NEW);
    ev(&e, L1E_LEFT, 0);
    CHECK(e.eq == EPS_EQ_PLUS);
    eps_set_avail(&e, 0);   /* the page was rebuilt and lost the rows: back to New Game */
    CHECK(e.eq == EPS_EQ_NEW && e.avail == 1u);
    /* an armed choice whose row is gone is not kept */
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 3, EPS_EQ_CONT, 0);
    CHECK(e.eq == EPS_EQ_NEW);
    /* OK on the first rows goes on to the next row, it never starts */
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 3, 0, 0);
    ev(&e, L1E_OK, 0);
    CHECK(e.sel == EPS_ROW_EQUIP && eps_take_request(&e) == EPS_REQ_NONE);
    ev(&e, L1E_OK, 0);
    CHECK(e.sel == EPS_ROW_P1 && eps_take_request(&e) == EPS_REQ_NONE);
    ev(&e, L1E_OK, 0);
    CHECK(e.sel == EPS_ROW_START && eps_take_request(&e) == EPS_REQ_NONE);
    /* the mouse: a click on a value cycles it, a click on Start starts, hover selects */
    ev(&e, L1E_HOVER, 0);
    CHECK(e.sel == EPS_ROW_EPISODE);
    ev(&e, L1E_CLICK, 0);
    CHECK(e.ep == 4 && e.sel == EPS_ROW_EPISODE);
    ev(&e, L1E_CLICK, EPS_ROW_START);
    CHECK(eps_take_request(&e) == EPS_REQ_START);
    ev(&e, L1E_CLICK, 7);   /* a row that is not there */
    CHECK(e.sel == EPS_ROW_START && eps_take_request(&e) == EPS_REQ_NONE);

    /* Off: Start is "Done" and works (the glue switches the armed episode off) even while blocked */
    eps_open(&e, 0, 0, EPS_BLOCK_COOP, 0, 0, 0);
    e.sel = EPS_ROW_START;
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_START);
    /* Co-Op Play off, an episode chosen: the values can be browsed, Start does nothing */
    eps_open(&e, 0, 0, EPS_BLOCK_COOP, 2, 0, 0);
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.ep == 3);
    e.sel = EPS_ROW_START;
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_NONE);
    /* a network guest: read-only */
    eps_open(&e, 0, 0, EPS_BLOCK_GUEST, 0, 0, 0);
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.ep == 0);
    ev(&e, L1E_BACK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_CLOSE);

    /* rel035: Change Places (the lobby's role setting) */
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 10, 0, 0);
    eps_set_role(&e, L1_LEAD, 0);
    e.sel = EPS_ROW_P1;
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.role == L1_PARTNER && e.role_changed == 1);
    ev(&e, L1E_LEFT, 0);
    CHECK(e.role == L1_LEAD && e.role_changed == 0);   /* back to the start value: nothing to write */
    ev(&e, L1E_CLICK, EPS_ROW_P1);
    CHECK(e.role == L1_PARTNER && e.role_changed == 1);
    ev(&e, L1E_CLICK, EPS_ROW_P2);   /* the information row does not react */
    CHECK(e.role == L1_PARTNER && e.sel == EPS_ROW_P1);
    {
        l1_view v;
        eps_view(&e, &v);
        /* Episode 10 starts with Parker (lead) and Jessica: player 1 plays the partner = Jessica */
        CHECK(strstr(v.rows[EPS_ROW_P1].value, "Jessica") && strstr(v.rows[EPS_ROW_P1].value, "< ") && v.rows[EPS_ROW_P1].kind == L1V_NORMAL);
        CHECK(strstr(v.rows[EPS_ROW_P2].value, "Parker") && v.rows[EPS_ROW_P2].kind == L1V_INFO);
        e.ep = 0;
        eps_view(&e, &v);
        CHECK(!strstr(v.rows[EPS_ROW_P1].value, "Jessica") && v.rows[EPS_ROW_P1].value[0] && v.rows[EPS_ROW_P2].value[0]);   /* Off: the words lead / partner */
    }
    /* final roles (a network session runs): shown, not changed */
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 4, 0, 0);
    eps_set_role(&e, L1_PARTNER, 1);
    e.sel = EPS_ROW_P1;
    ev(&e, L1E_RIGHT, 0);
    ev(&e, L1E_CLICK, EPS_ROW_P1);
    CHECK(e.role == L1_PARTNER && e.role_changed == 0);
    {
        l1_view v;
        eps_view(&e, &v);
        CHECK(v.rows[EPS_ROW_P1].kind == L1V_INFO && !strstr(v.rows[EPS_ROW_P1].value, "<"));
    }
    /* a guest sees the role read-only too */
    eps_open(&e, 0, 0, EPS_BLOCK_GUEST, 4, 0, 0);
    e.sel = EPS_ROW_P1;
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.role == L1_LEAD && e.role_changed == 0);
    /* the pairs of the first parts */
    {
        int a, b;
        eps_pair(0, &a, &b);
        CHECK(a == -1 && b == -1);
        eps_pair(1, &a, &b);
        CHECK(a == 0 && b == 2);   /* Jill, Parker */
        eps_pair(2, &a, &b);
        CHECK(a == 1 && b == 4);   /* Chris, Jessica */
        eps_pair(9, &a, &b);
        CHECK(a == 3 && b == 5);   /* Keith, Quint */
        eps_pair(10, &a, &b);
        CHECK(a == 2 && b == 4);   /* Parker leads */
        eps_pair(12, &a, &b);
        CHECK(a == 0 && b == 1);
    }

    /* the game's own names (the English built-ins here) */
    char nm[200];
    eps_name(nm, sizeof nm, 1);
    CHECK(!strcmp(nm, "Episode 1 - Into the Depths"));
    eps_name(nm, sizeof nm, 5);
    CHECK(!strcmp(nm, "Episode 5 - Secrets Uncovered"));
    eps_name(nm, sizeof nm, 12);
    CHECK(!strcmp(nm, "Episode 12 - The Queen Is Dead"));
    eps_name(nm, sizeof nm, 0);
    CHECK(nm[0] == 0);
    for (int ep = 1; ep <= 12; ep++) {
        eps_name(nm, sizeof nm, ep);
        CHECK(nm[0] && strlen(nm) > 12);
    }
    /* a stock text of another language (the glue loads it from the game's msg file) */
    l1_set_stock_text(L1K_EP05, "Эпизод 5");
    l1_set_stock_text(L1K_EPT05, "Тайное становится явным");
    eps_name(nm, sizeof nm, 5);
    CHECK(!strcmp(nm, "Эпизод 5 - Тайное становится явным"));
    l1_set_stock_text(L1K_EP05, NULL);
    l1_set_stock_text(L1K_EPT05, NULL);
    eps_name(nm, sizeof nm, 5);
    CHECK(!strcmp(nm, "Episode 5 - Secrets Uncovered"));

    /* the view, every language, every state: no empty line, no placeholder, no overflow */
    for (int lang = 0; lang < L1_LANGS; lang++) {
        for (int st = 0; st < 8; st++) {
            int block = st == 5 ? EPS_BLOCK_COOP : st == 6 ? EPS_BLOCK_GUEST : EPS_BLOCK_NONE;
            int ep = st == 0 ? 0 : st == 7 ? 12 : 5;
            int eq = st >= 1 && st <= 4 ? st - 1 : 0;
            eps_open(&e, lang, 0xFu, block, ep, eq, st & 1);
            e.sel = st % EPS_ROWS;
            l1_view v;
            eps_view(&e, &v);
            CHECK(v.nrows == EPS_ROWS && v.sel == e.sel);
            CHECK(v.title[0] && v.subtitle[0] && v.status[0] && v.hint[0] && v.leg_ok[0] && v.leg_back[0]);
            for (int i = 0; i < EPS_ROWS; i++) CHECK(v.rows[i].label[0] && (i == EPS_ROW_START || v.rows[i].value[0]));
            const char *all[] = {v.title, v.subtitle, v.status, v.hint, v.rows[0].label, v.rows[0].value, v.rows[1].label, v.rows[1].value, v.rows[2].label};
            for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
                CHECK(!has(all[i], "$1") && !has(all[i], "$2") && !has(all[i], "$3") && !has(all[i], "$4") && !has(all[i], "%s") && !has(all[i], "%%"));
            }
            if (!(strlen(v.status) < sizeof v.status - 1 && strlen(v.rows[1].value) < sizeof v.rows[1].value - 1)) printf("long: lang %d state %d status %d value %d\n", lang, st, (int)strlen(v.status), (int)strlen(v.rows[1].value));
            CHECK(strlen(v.status) < sizeof v.status - 1 && strlen(v.rows[1].value) < sizeof v.rows[1].value - 1);
            CHECK(v.rows[EPS_ROW_START].kind == (ep > 0 && block != EPS_BLOCK_NONE ? L1V_GREY : L1V_NORMAL));
            CHECK((block == EPS_BLOCK_NONE) == (v.status_kind == L1S_INFO));
            if (ep > 0 && block != EPS_BLOCK_GUEST) CHECK(v.rows[0].value[0] == '<' && has(v.rows[0].value, "5") == (ep == 5));
            if (ep == 0) CHECK(v.rows[EPS_ROW_EQUIP].kind == L1V_GREY);
            /* the strip */
            l1_strip_in si;
            memset(&si, 0, sizeof si);
            si.kind = L1G_EPS_ARMED;
            snprintf(si.name, sizeof si.name, "%s", "Episode 5 - X");
            char out[400];
            int k = -1;
            l1_strip_text(&si, lang, out, sizeof out, &k);
            CHECK(out[0] && has(out, "Episode 5 - X") && !has(out, "$") && !has(out, "%s") && k == L1S_INFO);
        }
    }
    /* the equipment values name the game's own rows (English words by default) */
    eps_open(&e, 0, 0xFu, EPS_BLOCK_NONE, 1, EPS_EQ_NEW, 0);
    char q[200];
    eps_equip_text(&e, EPS_EQ_NEW, q, sizeof q);
    CHECK(has(q, "Default equipment") && has(q, "New Game"));
    eps_equip_text(&e, EPS_EQ_CONT, q, sizeof q);
    CHECK(has(q, "co-op save") && has(q, "Continue"));
    eps_equip_text(&e, EPS_EQ_LOAD, q, sizeof q);
    CHECK(has(q, "Load Game"));
    eps_equip_text(&e, EPS_EQ_PLUS, q, sizeof q);
    CHECK(has(q, "New Game+"));

    printf("test_episel1: %d checks, %d failed\n", g_ok + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
