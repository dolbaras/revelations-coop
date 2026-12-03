/* test_cmdhide1.c (rel029a, extended rel030): the hide / put-back of the action-command manager's nodes (native/cmdhide1.h) against a simulated engine.
 * The list is DOUBLY linked and CIRCULAR as in the game (node +4 previous, +8 next, +0x10 command; the end sentinel is the container's own node at m + 0x30: its +4 = m + 0x34 is the tail, its +8 = m + 0x38 the head; read live on the N100);
 * the engine's removal of a command goes through the BACK links like 0x4130E0 (prev.next = next, next.prev = prev, then the node is freed / zeroed). Scenarios: the engine SORTS the list in the middle of the
 * call, destroys a visible command (the neighbours of a hidden node), destroys a hidden one. Real 32-bit memory (build: x86-windows-gnu): addresses are the pointers of the test's own arrays.
 * The 0.2.9 code (forward pointer only, kept below as the reference) must FAIL the removal scenarios (tester's crash exe+11b60, esi = 0: the visible predecessor was left pointing at a freed node);
 * the new code must pass every scenario, and after every scenario BOTH directions of the list must agree. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#define CH_RD(a) (*(volatile unsigned *)(uintptr_t)(a))
#define CH_WR(a, v) (*(volatile unsigned *)(uintptr_t)(a) = (v))
#define CH_LOG(...) do { printf("     log: "); printf(__VA_ARGS__); printf("\n"); } while (0)
#include "../native/cmdhide1.h"

static int fails, checks;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; printf("FAIL %s\n", msg); } else printf("ok   %s\n", msg); } while (0)

typedef struct { unsigned w[0x40]; } mem_t;
static mem_t mgr, nodes[16], cmds[16];
#define NODE(i) ((unsigned)(uintptr_t)&nodes[i])
#define CMD(i) ((unsigned)(uintptr_t)&cmds[i])
#define MGR ((unsigned)(uintptr_t)&mgr)
#define DUMMY (MGR + 0x30u)
#define ENDN DUMMY   /* the real list is CIRCULAR: the end sentinel is the container's own node at m + 0x30 (live dump 2026-12-03: [m+0x3C] = m+0x30, sentinel prev = tail, next = head) */
#define VT_LIVE 0xFEBBA8u
#define VT_DEAD 0x10D40FCu
#define VT_NODE 0xFEAC40u
#define NEXT(i) nodes[i].w[2]

static void build(int n, const int *prio)
{
    memset(&mgr, 0, sizeof mgr); memset(nodes, 0, sizeof nodes); memset(cmds, 0, sizeof cmds);
    for (int i = 0; i < n; i++) {
        nodes[i].w[0] = VT_NODE;
        nodes[i].w[4] = CMD(i);
        cmds[i].w[0] = VT_LIVE;
        cmds[i].w[6] = (unsigned)prio[i];
        nodes[i].w[1] = i == 0 ? DUMMY : NODE(i - 1);
        nodes[i].w[2] = i + 1 < n ? NODE(i + 1) : ENDN;
    }
    mgr.w[0x30 / 4] = 0xFEAC00u;
    mgr.w[0x34 / 4] = n ? NODE(n - 1) : DUMMY;   /* the sentinel's previous = the tail */
    mgr.w[0x38 / 4] = n ? NODE(0) : ENDN;        /* the sentinel's next = the head */
    mgr.w[0x3C / 4] = ENDN;
}
static int cmd_index(unsigned c) { for (int i = 0; i < 16; i++) if (c == CMD(i)) return i; return -1; }

/* the engine's sort: a stable relink of BOTH directions by command priority (descending), like the merge sort 0x411270 does */
static void engine_sort(void)
{
    unsigned order[16], n = 0;
    for (unsigned c = CH_RD(MGR + 0x38); c && c != ENDN && n < 16; c = CH_RD(c + 8))
        order[n++] = c;
    for (unsigned i = 1; i < n; i++) {
        unsigned x = order[i]; int j = (int)i - 1;
        while (j >= 0 && CH_RD(CH_RD(order[j] + 0x10) + 0x18) < CH_RD(CH_RD(x + 0x10) + 0x18)) { order[j + 1] = order[j]; j--; }
        order[j + 1] = x;
    }
    for (unsigned i = 0; i < n; i++) {
        CH_WR(order[i] + 8, i + 1 < n ? order[i + 1] : ENDN);
        CH_WR(order[i] + 4, i ? order[i - 1] : DUMMY);
    }
    CH_WR(ENDN + 4, n ? order[n - 1] : DUMMY);   /* sentinel.prev = tail */
    CH_WR(MGR + 0x38, n ? order[0] : ENDN);
}
/* the engine's removal (0x4130E0): the node is FOUND from the head; when it is in the list: prev.next = next, next.prev = prev through the node's OWN links, then the node and its command die */
static void engine_destroy(int i)
{
    unsigned x = NODE(i), found = 0;
    for (unsigned c = CH_RD(MGR + 0x38); c && c != ENDN; c = CH_RD(c + 8))
        if (c == x) { found = 1; break; }
    if (found) {
        unsigned p = CH_RD(x + 4), s = CH_RD(x + 8);
        if (p) CH_WR(p + 8, s);
        if (s) CH_WR(s + 4, p);
    }
    nodes[i].w[0] = 0; nodes[i].w[1] = 0; nodes[i].w[2] = 0; nodes[i].w[4] = 0; cmds[i].w[0] = VT_DEAD;
}

/* a walk like the last loop of 0x412600 and the walk of 0x411B30: -1 when a node with next 0 / a cycle / a dead command / a node whose back link disagrees is met (the crash, or a corrupt list) */
static int walk(int *seen)
{
    int n = 0;
    unsigned prev = DUMMY;
    for (unsigned c = CH_RD(MGR + 0x38); c != ENDN; prev = c, c = CH_RD(c + 8)) {
        if (!c || n > 40) return -1;
        unsigned cmd = CH_RD(c + 0x10);
        if (!cmd || CH_RD(cmd) != VT_LIVE || CH_RD(c) != VT_NODE) return -1;
        if (CH_RD(c + 4) != prev) return -2;   /* a back link that disagrees: the engine's next removal corrupts the list */
        if (seen) seen[cmd_index(cmd)]++;
        n++;
    }
    if (CH_RD(ENDN + 4) != prev) return -2;   /* sentinel.prev = tail */
    return n;
}

/* ---- the 0.2.9 code, kept as the reference of the bug: forward pointer of the remembered predecessor only ---- */
typedef struct { unsigned node, prev, nxt, cmd, vt; } o29_rec;
static unsigned o29_hide(unsigned m, cmdh_decide_fn decide, void *ctx, o29_rec *h, unsigned max)
{
    unsigned n = 0, head = CH_RD(m + 0x38), end = CH_RD(m + 0x3C), prev = 0, cur = head;
    for (unsigned guard = 0; cur && cur != end && guard < 64 && n < max; guard++) {
        unsigned cmd = CH_RD(cur + 0x10), next = CH_RD(cur + 8);
        if (cmd > 0x10000 && decide(cmd, ctx)) {
            h[n].node = cur, h[n].prev = prev, h[n].nxt = next, h[n].cmd = cmd, h[n].vt = CH_RD(cmd);
            n++;
            if (prev) CH_WR(prev + 8, next); else CH_WR(m + 0x38, next);
        } else prev = cur;
        cur = next;
    }
    return n;
}
static void o29_restore(unsigned m, unsigned n, const o29_rec *h)
{
    for (unsigned k = n; k-- > 0;) {
        unsigned node = h[k].node;
        if (CH_RD(node + 0x10) != h[k].cmd || CH_RD(h[k].cmd) != h[k].vt) continue;
        unsigned at = h[k].prev ? CH_RD(h[k].prev + 8) : CH_RD(m + 0x38);
        int in_list = 1;
        if (h[k].prev) { in_list = 0; for (unsigned c = CH_RD(m + 0x38); c && c != CH_RD(m + 0x3C); c = CH_RD(c + 8)) if (c == h[k].prev) in_list = 1; }
        if (CH_RD(node + 8) == h[k].nxt && at == h[k].nxt && in_list) {
            if (h[k].prev) CH_WR(h[k].prev + 8, node); else CH_WR(m + 0x38, node);
        } else {
            CH_WR(node + 8, CH_RD(m + 0x38));
            CH_WR(m + 0x38, node);
        }
    }
}

static int dec(unsigned c, void *x) { (void)x; return cmd_index(c) < 3; }
static int hide_odd(unsigned cmd, void *ctx) { (void)ctx; return (cmd_index(cmd) & 1) == 1; }   /* the commands 1, 3, 5 ... belong to the other human */

static void scenario(const char *name, int use_new, int sc)
{
    int prio[6] = {50, 40, 30, 20, 10, 5};
    build(6, prio);
    cmdh_rec h[24]; o29_rec ho[24];
    unsigned n = use_new ? cmdh_hide(MGR, hide_odd, NULL, h, 24) : o29_hide(MGR, hide_odd, NULL, ho, 24);
    /* visible now: 0 2 4 */
    if (sc == 0) { cmds[4].w[6] = 99; }                          /* the priorities of the visible commands change: the sort reorders them (4 0 2) */
    if (sc == 1) { engine_sort(); engine_destroy(2); }           /* a visible command (2) is destroyed in the call (the picked up item): the hidden 1 before it and 3 after it are its neighbours */
    if (sc == 2) { engine_destroy(3); }                          /* a hidden command is destroyed meanwhile: the engine does not find it in the list */
    if (sc == 3) { cmds[0].w[6] = 1; cmds[2].w[6] = 2; cmds[4].w[6] = 3; }   /* reversed order */
    if (sc == 4) { engine_destroy(4); engine_destroy(0); }       /* the last visible one before the end sentinel and the head */
    if (sc == 0 || sc == 3) engine_sort();
    if (use_new) cmdh_restore(MGR, n, h); else o29_restore(MGR, n, ho);
    int seen[16] = {0};
    int w = walk(seen);
    char msg[160];
    int ok = w >= 0;
    int live = 6;
    if (sc == 1) live = 5;
    if (sc == 2) live = 5;
    if (sc == 4) live = 4;
    if (ok) {
        ok = (w == live);
        for (int i = 0; i < 6 && ok; i++) {
            int gone = (sc == 1 && i == 2) || (sc == 2 && i == 3) || (sc == 4 && (i == 4 || i == 0));
            if (seen[i] != (gone ? 0 : 1)) ok = 0;   /* every live command exactly once */
        }
    }
    snprintf(msg, sizeof msg, "%s: %s scenario %d (walk %d)", name, use_new ? "NEW" : "0.2.9", sc, w);
    if (use_new) CHECK(ok, msg);
    else { checks++; printf("%s   %s\n", ok ? "(0.2.9 code survived)" : "(0.2.9 code broken, as expected)", msg); }
}

/* the tester's crash as a sequence: hide, a visible neighbour is destroyed, put-back, then the engine's NEXT removal of the put-back node's successor and a full walk (what crashed 2 s later) */
static void sequence_after(int use_new)
{
    int prio[6] = {50, 40, 30, 20, 10, 5};
    build(6, prio);
    cmdh_rec h[24]; o29_rec ho[24];
    unsigned n = use_new ? cmdh_hide(MGR, hide_odd, NULL, h, 24) : o29_hide(MGR, hide_odd, NULL, ho, 24);
    engine_destroy(2);
    if (use_new) cmdh_restore(MGR, n, h); else o29_restore(MGR, n, ho);
    engine_destroy(4);   /* a later removal through the back links */
    engine_destroy(1);   /* ... and of the command that was hidden and put back */
    int seen[16] = {0};
    int w = walk(seen);
    char msg[160];
    snprintf(msg, sizeof msg, "%s: removals after the put-back leave a walkable, consistent list (walk %d)", use_new ? "NEW" : "0.2.9", w);
    if (use_new) CHECK(w == 3 && seen[0] == 1 && seen[3] == 1 && seen[5] == 1, msg);
    else { checks++; printf("%s   %s\n", w == 3 ? "(0.2.9 code survived)" : "(0.2.9 code broken, as expected)", msg); }
}

int main(void)
{
    const char *nm[5] = {"sorted in the call", "visible command destroyed", "hidden command destroyed", "reversed by the sort", "head and last visible destroyed"};
    for (int sc = 0; sc < 5; sc++) { scenario(nm[sc], 0, sc); scenario(nm[sc], 1, sc); }
    sequence_after(0); sequence_after(1);

    /* nothing destroyed: untouched, both directions equal */
    {
        int prio[4] = {4, 3, 2, 1}; build(4, prio);
        cmdh_rec h[24]; unsigned n = cmdh_hide(MGR, hide_odd, NULL, h, 24);
        CHECK(CH_RD(NODE(0) + 8) == NODE(2) && CH_RD(NODE(2) + 4) == NODE(0), "while hidden: the neighbours are joined both ways");
        cmdh_restore(MGR, n, h);
        int seen[16] = {0};
        CHECK(n == 2 && walk(seen) == 4 && NEXT(0) == NODE(1) && NEXT(1) == NODE(2), "no engine change: the old places are restored exactly (both directions)");
    }
    /* a run of consecutive hidden nodes at the head: order kept */
    {
        int prio[5] = {5, 4, 3, 2, 1}; build(5, prio);
        unsigned n; cmdh_rec h[24];
        n = cmdh_hide(MGR, dec, NULL, h, 24);
        CHECK(CH_RD(MGR + 0x38) == NODE(3) && CH_RD(NODE(3) + 4) == DUMMY, "a hidden run at the head: the head word and the new head's back link are the container's node");
        cmdh_restore(MGR, n, h);
        CHECK(n == 3 && CH_RD(MGR + 0x38) == NODE(0) && NEXT(0) == NODE(1) && NEXT(1) == NODE(2) && NEXT(2) == NODE(3) && walk(NULL) == 5, "a hidden run at the head is rebuilt in order");
    }
    /* the end of the list */
    {
        int prio[3] = {3, 2, 1}; build(3, prio);
        cmdh_rec h[24]; unsigned n = cmdh_hide(MGR, hide_odd, NULL, h, 24);
        cmdh_restore(MGR, n, h);
        CHECK(n == 1 && NEXT(0) == NODE(1) && NEXT(1) == NODE(2) && NEXT(2) == ENDN && walk(NULL) == 3, "a hidden node in the middle goes back");
    }
    /* the last node hidden (its next is the end sentinel) */
    {
        int prio[3] = {3, 2, 1}; build(3, prio);
        cmdh_rec h[24]; unsigned n = cmdh_hide(MGR, dec, NULL, h, 24);   /* 0, 1, 2 all hidden: empty list */
        CHECK(n == 3 && CH_RD(MGR + 0x38) == ENDN && CH_RD(ENDN + 4) == DUMMY, "everything hidden: the list is empty and consistent");
        cmdh_restore(MGR, n, h);
        CHECK(walk(NULL) == 3, "everything hidden, put back: three nodes, consistent");
    }
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
