/* test_episel1.c - rel036: the Campaign Lobby model (native/episel1.h, the successor of rel034's Episode Select and rel035's Change Places): the section ids, the navigation and
 * the values, the equipment values the Campaign page offers, the outfit / co-op requests, Switch character (Y), the blocks (Co-Op Play off, a network guest), the card (episode
 * picture, names, portraits), the texts in the 13 languages (no empty text, no placeholder left, the game's own episode names).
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
static void evc(eps_t *e, int ch)
{
    l1_event x = {L1E_CHAR, 0, ch};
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

    /* the pictures: every episode has a stage tile of the 5 x 6 atlas, the monster is Episode 11 (the tester's mockup); the portraits are in the atlas's first 26 tiles */
    CHECK(eps_ep_tile(0) == 29 && eps_ep_tile(13) == -1);   /* Off: the "?" picture */
    for (int ep = 1; ep <= 12; ep++) CHECK(eps_ep_tile(ep) >= 0 && eps_ep_tile(ep) < 29);
    CHECK(eps_ep_tile(11) == 23);
    for (int ep = 1; ep <= 12; ep++)
        for (int q = ep + 1; q <= 12; q++) CHECK(eps_ep_tile(ep) != eps_ep_tile(q));   /* no two episodes share a picture */
    for (int p = 0; p < 8; p++) CHECK(eps_face_tile(p) >= 0 && eps_face_tile(p) <= EPS_TILE_QUESTION);
    CHECK(eps_face_tile(0) != eps_face_tile(1) && eps_face_tile(2) != eps_face_tile(4) && eps_face_tile(3) == EPS_TILE_QUESTION);

    /* the page has New Game only (a co-op game without a co-op save): the equipment never leaves it; the cursor starts on Ready */
    eps_t e;
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 0, 0, 0);
    CHECK(e.ep == 0 && e.eq == EPS_EQ_NEW && e.sel == EPS_ROW_START && e.avail == 1u);
    e.sel = EPS_ROW_EPISODE;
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
    ev(&e, L1E_OK, 0);   /* A on the episode row goes to the next value too */
    CHECK(e.ep == 0 && e.sel == EPS_ROW_EPISODE && eps_take_request(&e) == EPS_REQ_NONE);
    e.ep = 12;
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_EQUIP);
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.eq == EPS_EQ_NEW);
    ev(&e, L1E_LEFT, 0);
    CHECK(e.eq == EPS_EQ_NEW);
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_OUTFIT);
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_COOP);
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_START);
    ev(&e, L1E_DOWN, 0);
    CHECK(e.sel == EPS_ROW_EPISODE);   /* wraps */
    ev(&e, L1E_UP, 0);
    CHECK(e.sel == EPS_ROW_START);
    ev(&e, L1E_UP, 0);
    CHECK(e.sel == EPS_ROW_COOP);   /* and upwards */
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
    e.sel = EPS_ROW_EQUIP;
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.eq == EPS_EQ_PLUS);
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.eq == EPS_EQ_NEW);   /* wraps through New Game */
    ev(&e, L1E_OK, 0);
    CHECK(e.eq == EPS_EQ_CONT);   /* A goes on to the next value */
    ev(&e, L1E_LEFT, 0);
    CHECK(e.eq == EPS_EQ_NEW);
    ev(&e, L1E_LEFT, 0);
    CHECK(e.eq == EPS_EQ_PLUS);
    eps_set_avail(&e, 0);   /* the page was rebuilt and lost the rows: back to New Game */
    CHECK(e.eq == EPS_EQ_NEW && e.avail == 1u);
    /* an armed choice whose row is gone is not kept */
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 3, EPS_EQ_CONT, 0);
    CHECK(e.eq == EPS_EQ_NEW);
    /* Off: the equipment row does not change (nothing to equip) */
    eps_open(&e, 0, 0xFu, EPS_BLOCK_NONE, 0, 0, 0);
    e.sel = EPS_ROW_EQUIP;
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.eq == EPS_EQ_NEW);

    /* Select Outfit and Co-Op Play: requests for the glue; the outfit row only when the page has it */
    eps_open(&e, 0, EPS_AV_OUTFIT, EPS_BLOCK_NONE, 3, 0, 0);
    CHECK(eps_outfit_ok(&e));
    e.sel = EPS_ROW_OUTFIT;
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_OUTFIT);
    e.sel = EPS_ROW_COOP;
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_COOP);
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 3, 0, 0);
    CHECK(!eps_outfit_ok(&e));
    e.sel = EPS_ROW_OUTFIT;
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_NONE);
    {
        l1_view v;
        eps_view(&e, &v);
        CHECK(v.rows[EPS_ROW_OUTFIT].kind == L1V_GREY && v.rows[EPS_ROW_COOP].kind == L1V_NORMAL);
    }
    /* a guest and a blocked game can open the outfit page and the co-op page too (they are personal / the room) */
    eps_open(&e, 0, EPS_AV_OUTFIT, EPS_BLOCK_GUEST, 0, 0, 0);
    e.sel = EPS_ROW_OUTFIT;
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_OUTFIT);
    e.sel = EPS_ROW_COOP;
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_COOP);

    /* the mouse: hover selects, a click does what A does on that row */
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 3, 0, 0);
    ev(&e, L1E_HOVER, EPS_ROW_EPISODE);
    CHECK(e.sel == EPS_ROW_EPISODE);
    ev(&e, L1E_CLICK, EPS_ROW_EPISODE);
    CHECK(e.ep == 4 && e.sel == EPS_ROW_EPISODE);
    ev(&e, L1E_CLICK, EPS_ROW_START);
    CHECK(eps_take_request(&e) == EPS_REQ_START);
    ev(&e, L1E_CLICK, 7);   /* a row that is not there */
    CHECK(e.sel == EPS_ROW_START && eps_take_request(&e) == EPS_REQ_NONE);

    /* Off: Ready is "Done" and works (the glue switches an armed episode off) even while blocked */
    eps_open(&e, 0, 0, EPS_BLOCK_COOP, 0, 0, 0);
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_START);
    /* Co-Op Play off, an episode chosen: the values can be browsed, Ready does nothing */
    eps_open(&e, 0, 0, EPS_BLOCK_COOP, 2, 0, 0);
    e.sel = EPS_ROW_EPISODE;
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.ep == 3);
    e.sel = EPS_ROW_START;
    ev(&e, L1E_OK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_NONE);
    /* a network guest: read-only */
    eps_open(&e, 0, 0, EPS_BLOCK_GUEST, 0, 0, 0);
    e.sel = EPS_ROW_EPISODE;
    ev(&e, L1E_RIGHT, 0);
    CHECK(e.ep == 0);
    ev(&e, L1E_OK, 0);
    CHECK(e.ep == 0);
    ev(&e, L1E_BACK, 0);
    CHECK(eps_take_request(&e) == EPS_REQ_CLOSE);

    /* rel036: Switch character: the pad's Y (L1E_SWITCH) and the key Y (a typed y / Y) */
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 10, 0, 0);
    eps_set_role(&e, L1_LEAD, 0);
    ev(&e, L1E_SWITCH, 0);
    CHECK(e.role == L1_PARTNER && e.role_changed == 1);
    ev(&e, L1E_SWITCH, 0);
    CHECK(e.role == L1_LEAD && e.role_changed == 0);   /* back to the start value: nothing to write */
    evc(&e, 'y');
    CHECK(e.role == L1_PARTNER && e.role_changed == 1);
    evc(&e, 'Y');
    CHECK(e.role == L1_LEAD && e.role_changed == 0);
    evc(&e, 'x');
    CHECK(e.role == L1_LEAD && e.role_changed == 0);
    {
        l1_view v;
        ev(&e, L1E_SWITCH, 0);
        eps_view(&e, &v);
        /* Episode 10 starts with Parker (lead) and Jessica: player 1 plays the partner = Jessica */
        CHECK(strstr(v.pl_name[0], "Jessica") && strstr(v.pl_name[1], "Parker"));
        CHECK(v.pl_tile[0] == eps_face_tile(4) && v.pl_tile[1] == eps_face_tile(2));
        CHECK(has(v.pl_who[0], "1") && has(v.pl_who[1], "2") && v.leg_y[0]);
        ev(&e, L1E_SWITCH, 0);
        eps_view(&e, &v);
        CHECK(strstr(v.pl_name[0], "Parker") && strstr(v.pl_name[1], "Jessica") && v.pl_tile[0] == eps_face_tile(2));
        e.ep = 0;
        eps_view(&e, &v);
        CHECK(!strstr(v.pl_name[0], "Jessica") && v.pl_name[0][0] && v.pl_name[1][0] && v.pl_tile[0] == EPS_TILE_QUESTION);   /* Off: the words lead / partner, the "?" portrait */
    }
    /* final roles (a network session runs): shown, not changed, no Y in the legend */
    eps_open(&e, 0, 0, EPS_BLOCK_NONE, 4, 0, 0);
    eps_set_role(&e, L1_PARTNER, 1);
    ev(&e, L1E_SWITCH, 0);
    evc(&e, 'y');
    CHECK(e.role == L1_PARTNER && e.role_changed == 0);
    {
        l1_view v;
        eps_view(&e, &v);
        CHECK(!v.leg_y[0]);
    }
    /* a guest sees the role read-only too */
    eps_open(&e, 0, 0, EPS_BLOCK_GUEST, 4, 0, 0);
    ev(&e, L1E_SWITCH, 0);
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
    {
        l1_view v;
        eps_open(&e, 6, 0, EPS_BLOCK_NONE, 5, 0, 0);
        eps_view(&e, &v);
        CHECK(!strcmp(v.ep_num, "Эпизод 5") && !strcmp(v.ep_title, "Тайное становится явным") && v.ep_tile == eps_ep_tile(5));
    }
    l1_set_stock_text(L1K_EP05, NULL);
    l1_set_stock_text(L1K_EPT05, NULL);
    eps_name(nm, sizeof nm, 5);
    CHECK(!strcmp(nm, "Episode 5 - Secrets Uncovered"));
    /* the game's own words of the menu rows (stock texts, English fallbacks) */
    {
        l1_view v;
        eps_open(&e, 0, EPS_AV_OUTFIT, EPS_BLOCK_NONE, 3, 0, 0);
        eps_view(&e, &v);
        CHECK(!strcmp(v.rows[EPS_ROW_OUTFIT].label, "Select Outfit") && !strcmp(v.rows[EPS_ROW_START].label, "Ready"));
        e.sel = EPS_ROW_START;
        eps_view(&e, &v);
        CHECK(!strcmp(v.hint, "Starts the game.") && !strcmp(v.leg_y, "Change characters."));
        CHECK(!strcmp(v.title, "Campaign Lobby") && v.camp == 1 && v.nrows == EPS_ROWS);
        l1_set_stock_text(L1K_OUTFIT, "Выбрать костюм");
        eps_view(&e, &v);
        CHECK(!strcmp(v.rows[EPS_ROW_OUTFIT].label, "Выбрать костюм"));
        l1_set_stock_text(L1K_OUTFIT, NULL);
    }

    /* the view, every language, every state: no empty line, no placeholder, no overflow */
    for (int lang = 0; lang < L1_LANGS; lang++) {
        for (int st = 0; st < 8; st++) {
            int block = st == 5 ? EPS_BLOCK_COOP : st == 6 ? EPS_BLOCK_GUEST : EPS_BLOCK_NONE;
            int ep = st == 0 ? 0 : st == 7 ? 12 : 5;
            int eq = st >= 1 && st <= 4 ? st - 1 : 0;
            eps_open(&e, lang, 0xFu | EPS_AV_OUTFIT, block, ep, eq, st & 1);
            e.sel = st % EPS_ROWS;
            l1_view v;
            eps_view(&e, &v);
            CHECK(v.nrows == EPS_ROWS && v.sel == e.sel && v.camp == 1);
            CHECK(v.title[0] && v.status[0] && v.hint[0] && v.leg_ok[0] && v.leg_back[0] && v.eq_label[0] && v.eq_text[0] && v.ep_num[0] && v.pl_who[0][0] && v.pl_who[1][0] && v.pl_name[0][0] && v.pl_name[1][0]);
            CHECK((ep > 0) == (v.ep_title[0] != 0) && v.ep_tile >= 0);
            CHECK(v.leg_y[0] != 0 || block == EPS_BLOCK_GUEST);
            for (int i = 0; i < EPS_ROWS; i++) CHECK(v.rows[i].label[0]);
            const char *all[] = {v.title, v.status, v.hint, v.rows[0].label, v.rows[1].label, v.rows[2].label, v.rows[3].label, v.rows[4].label, v.eq_text, v.eq_label, v.ep_num, v.pl_who[0], v.pl_who[1], v.pl_name[0], v.leg_y};
            for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
                CHECK(!has(all[i], "$1") && !has(all[i], "$2") && !has(all[i], "$3") && !has(all[i], "$4") && !has(all[i], "%s") && !has(all[i], "%%"));
            }
            CHECK(strlen(v.status) < sizeof v.status - 1 && strlen(v.eq_text) < sizeof v.eq_text - 1 && strlen(v.pl_name[0]) < sizeof v.pl_name[0] - 1);
            CHECK(v.rows[EPS_ROW_START].kind == (ep > 0 && block != EPS_BLOCK_NONE ? L1V_GREY : L1V_NORMAL));
            CHECK((block == EPS_BLOCK_NONE) == (v.status_kind == L1S_INFO));
            if (ep == 0) CHECK(v.rows[EPS_ROW_EQUIP].kind == L1V_GREY);
            for (int r = 0; r < EPS_ROWS; r++) {   /* the row help of each row, in every language */
                e.sel = r;
                eps_view(&e, &v);
                CHECK(v.hint[0] && !has(v.hint, "$"));
            }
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
        /* the new texts of every language are real translations (not the English fallback) */
        if (lang > 0) {
            static const int ids[] = {L1T_CL_TITLE, L1T_CL_MAIN, L1T_CL_SECOND, L1T_CL_HELP_EP, L1T_CL_HELP_OUTFIT, L1T_CL_HELP_COOP};
            for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) CHECK(strcmp(l1_text(ids[i], lang), l1_text(ids[i], 0)) != 0);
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

    /* the input layer: the pad's Y button gives L1E_SWITCH (once per press) while the screen is open */
    {
        l1_input in;
        l1_raw raw;
        l1_event evs[8];
        int want;
        memset(&raw, 0, sizeof raw);
        l1_input_reset(&in);
        l1_input_poll(&in, &raw, 1000, 1, evs, 8, &want);   /* arms (nothing held) */
        l1_input_poll(&in, &raw, 1100, 1, evs, 8, &want);
        raw.pad_buttons[0] = 0x8000;   /* Y */
        int n = l1_input_poll(&in, &raw, 1200, 1, evs, 8, &want);
        CHECK(n == 1 && evs[0].kind == L1E_SWITCH);
        n = l1_input_poll(&in, &raw, 1300, 1, evs, 8, &want);   /* held: no repeat */
        CHECK(n == 0);
        raw.pad_buttons[0] = 0;
        l1_input_poll(&in, &raw, 1400, 1, evs, 8, &want);
        raw.pad_buttons[1] = 0x8000;   /* the second pad's Y too */
        n = l1_input_poll(&in, &raw, 1500, 1, evs, 8, &want);
        CHECK(n == 1 && evs[0].kind == L1E_SWITCH);
    }

    printf("test_episel1: %d checks, %d failed\n", g_ok + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
