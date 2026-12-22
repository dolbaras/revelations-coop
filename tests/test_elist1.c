/* test_elist1.c - rel036: the per-unit enemy list (native/elist1.h) against a simulated engine memory:
 * the engine's own insert (0x6A70D0, list.h 0x2B3) and erase (0x8AF920), the crash of the tester's 3-1 log (a node linked in a list the mod left full when it flipped a unit's kind),
 * and what the fix does (empty before the kind goes back, skip a linked insert). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../native/elist1.h"

#define BASE 0x25000000u
#define SIZE 0x400000u
static uint32_t *mem;
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static uint32_t *at(uint32_t a) { return (a >= BASE && a + 4 <= BASE + SIZE) ? &mem[(a - BASE) / 4] : NULL; }
static int rd(void *ctx, uint32_t a, uint32_t *out) { (void)ctx; uint32_t *p = at(a); if (!p) return 0; *out = *p; return 1; }
static uint32_t R(uint32_t a) { return *at(a); }
static void W(uint32_t a, uint32_t v) { *at(a) = v; }
static el1_mem M = {rd, NULL};

/* the constructor 0x6B7660: list object, sentinel, begin = end = prev = sentinel */
static void unit_ctor(uint32_t u)
{
    uint32_t s = u + EL1_SENT;
    W(u + EL1_LIST, EL1_VT_LIST);
    W(s, EL1_VT_SENT), W(s + 8, 0), W(s + 4, 0);
    W(u + EL1_END, s), W(u + EL1_BEGIN, s), W(u + EL1_PREV, s);
}
/* an enemy's own node: the node of the enemy at enemy + 0x1050, unlinked */
static uint32_t enemy_node(uint32_t e) { W(e + EL1_NODE_IN_ENEMY, EL1_VT_SENT); W(e + EL1_NODE_IN_ENEMY + 4, 0); W(e + EL1_NODE_IN_ENEMY + 8, 0); W(e + EL1_NODE_IN_ENEMY + 0x10, e); return e + EL1_NODE_IN_ENEMY; }
/* 0x6A70D0: insert value before pos; returns 0 = the engine's assertion (the game dies) */
static int eng_insert(uint32_t pos, uint32_t value)
{
    if (R(value + 4) != 0 || R(value + 8) != 0) return 0;
    uint32_t pp = R(pos + 4);
    W(value + 4, pp), W(value + 8, pos);
    if (pp) W(pp + 8, value);
    W(pos + 4, value);
    return 1;
}
/* append at the end of a unit's list (what 0x6B35B0 does when no node is farther: insert before the end word) */
static int unit_add(uint32_t u, uint32_t node) { return eng_insert(R(u + EL1_END), node); }
/* 0x8AF920 erase [first, last): unlink each node, zero its links */
static void eng_erase(uint32_t first, uint32_t last)
{
    uint32_t p = first;
    while (p != last) {
        uint32_t nx = R(p + 8), pv = R(p + 4);
        if (pv) W(pv + 8, nx);
        if (nx) W(nx + 4, pv);
        W(p + 8, 0), W(p + 4, 0);
        p = nx;
    }
}

/* the mod's fix 1: the whole-list erase guarded by the structure check */
static int fix_clear(uint32_t u)
{
    int n = el1_count(&M, u);
    if (n <= 0) return n;
    eng_erase(R(u + EL1_BEGIN), R(u + EL1_END));
    return n;
}
/* fix 2: the insert as the hook does it */
static int guarded_insert(uint32_t pos, uint32_t value, int *skipped)
{
    if (el1_would_assert(R(value + 4), R(value + 8))) { (*skipped)++; return 1; }
    return eng_insert(pos, value);
}

int main(void)
{
    mem = calloc(SIZE / 4, 4);
    uint32_t partner = BASE + 0x10000, hunk = BASE + 0x40000, e1 = BASE + 0x80000, e2 = BASE + 0x82000, e3 = BASE + 0x84000;
    unit_ctor(partner), unit_ctor(hunk);
    CHECK(el1_count(&M, partner) == 0);
    CHECK(el1_count(&M, BASE + 0x200000) == -1);   /* not a unit */

    /* Hunk (kind 1) sees two enemies */
    uint32_t n1 = enemy_node(e1), n2 = enemy_node(e2), n3 = enemy_node(e3);
    CHECK(unit_add(hunk, n1) && unit_add(hunk, n2));
    CHECK(el1_count(&M, hunk) == 2);
    CHECK(el1_holder(&M, n1) == hunk && el1_holder(&M, n2) == hunk);
    CHECK(el1_holder(&M, n3) == 0);   /* unlinked: nobody */

    /* THE BUG: Hunk is parked (kind back to 2) with the list full; the partner (kind 1 again) finds the same enemy */
    CHECK(unit_add(partner, n1) == 0);   /* the stock assertion = the tester's crash */
    CHECK(unit_add(partner, n3) == 1);   /* another enemy is fine */

    /* FIX 1: the list is emptied before the kind goes back */
    CHECK(fix_clear(hunk) == 2);
    CHECK(el1_count(&M, hunk) == 0);
    CHECK(R(n1 + 4) == 0 && R(n1 + 8) == 0 && R(n2 + 4) == 0 && R(n2 + 8) == 0);
    CHECK(unit_add(partner, n1) == 1);
    CHECK(el1_count(&M, partner) == 2);
    CHECK(el1_holder(&M, n1) == partner);
    CHECK(fix_clear(hunk) == 0);   /* an empty list: nothing to do */

    /* a damaged / foreign list is never touched */
    W(hunk + EL1_END, 0x1234);
    CHECK(el1_count(&M, hunk) == -1 && fix_clear(hunk) == -1);
    W(hunk + EL1_END, hunk + EL1_SENT);
    W(hunk + EL1_LIST, 0);
    CHECK(el1_count(&M, hunk) == -1);
    W(hunk + EL1_LIST, EL1_VT_LIST);

    /* FIX 2: a linked node is skipped, the game goes on */
    int sk = 0;
    CHECK(guarded_insert(R(hunk + EL1_END), n1, &sk) == 1 && sk == 1);
    CHECK(el1_count(&M, hunk) == 0 && el1_count(&M, partner) == 2);
    CHECK(guarded_insert(R(hunk + EL1_END), n2, &sk) == 1 && sk == 1 && el1_count(&M, hunk) == 1);   /* n2 was free: inserted */

    /* the walk survives a broken ring */
    W(n1 + 8, 0);
    CHECK(el1_holder(&M, n1) == 0);
    CHECK(el1_would_assert(0, 0) == 0 && el1_would_assert(1, 0) == 1 && el1_would_assert(0, 1) == 1);

    printf("test_elist1: %d checks, %d failed\n", checks, fails);
    free(mem);
    return fails != 0;
}
