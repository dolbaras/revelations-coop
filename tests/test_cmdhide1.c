/* test_cmdhide1.c (rel029a): the hide / put-back of the action-command manager's nodes (native/cmdhide1.h) against a simulated engine that SORTS the list in the middle of the call and destroys a
 * command in it (issue #3 crash exe+13070). Real 32-bit memory (build: x86-windows-gnu): addresses are the pointers of the test's own arrays.
 * The OLD put-back (0.2.8: "after the remembered predecessor") is run on the same scenarios and must FAIL them (that is the bug), the new one must pass. */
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

/* manager: +0x38 head, +0x3C end node. node: +8 next, +0x10 command. command: +0 vtable, +0x18 priority (the sort key) */
typedef struct { unsigned w[0x40]; } mem_t;
static mem_t mgr, endn, nodes[16], cmds[16];
#define NODE(i) ((unsigned)(uintptr_t)&nodes[i])
#define CMD(i) ((unsigned)(uintptr_t)&cmds[i])
#define MGR ((unsigned)(uintptr_t)&mgr)
#define ENDN ((unsigned)(uintptr_t)&endn)
#define VT_LIVE 0xFEBBA8u
#define VT_DEAD 0x10D40FCu
#define NEXT(i) nodes[i].w[2]

static void build(int n, const int *prio)
{
    memset(&mgr, 0, sizeof mgr); memset(&endn, 0, sizeof endn); memset(nodes, 0, sizeof nodes); memset(cmds, 0, sizeof cmds);
    for (int i = 0; i < n; i++) {
        nodes[i].w[4] = CMD(i);
        cmds[i].w[0] = VT_LIVE;
        cmds[i].w[6] = (unsigned)prio[i];
        nodes[i].w[2] = i + 1 < n ? NODE(i + 1) : ENDN;
    }
    mgr.w[0x38 / 4] = NODE(0);
    mgr.w[0x3C / 4] = ENDN;
}
static int cmd_index(unsigned c) { for (int i = 0; i < 16; i++) if (c == CMD(i)) return i; return -1; }

/* the engine's sort: a stable relink of the +8 pointers by command priority (descending), like the merge sort 0x411270 does */
static void engine_sort(void)
{
    unsigned order[16], n = 0;
    for (unsigned c = CH_RD(MGR + 0x38); c && c != ENDN && n < 16; c = CH_RD(c + 8))
        order[n++] = c;
    for (unsigned i = 1; i < n; i++) {   /* insertion sort, stable */
        unsigned x = order[i]; int j = (int)i - 1;
        while (j >= 0 && CH_RD(CH_RD(order[j] + 0x10) + 0x18) < CH_RD(CH_RD(x + 0x10) + 0x18)) { order[j + 1] = order[j]; j--; }
        order[j + 1] = x;
    }
    for (unsigned i = 0; i < n; i++) CH_WR(order[i] + 8, i + 1 < n ? order[i + 1] : ENDN);
    CH_WR(MGR + 0x38, n ? order[0] : ENDN);
}
/* the engine destroys the command of node i that is in the list: unlinks the node (finds the predecessor from the head), zeroes it, kills the command */
static void engine_destroy_linked(int i)
{
    unsigned x = NODE(i), pred = 0;
    for (unsigned c = CH_RD(MGR + 0x38); c && c != ENDN; pred = c, c = CH_RD(c + 8))
        if (c == x) { if (pred) CH_WR(pred + 8, CH_RD(x + 8)); else CH_WR(MGR + 0x38, CH_RD(x + 8)); break; }
    nodes[i].w[2] = 0; nodes[i].w[4] = 0; cmds[i].w[0] = VT_DEAD;
}
/* the engine destroys the command of node i that is NOT in the list (it was hidden): nothing to unlink, the node is freed and zeroed */
static void engine_destroy_hidden(int i) { nodes[i].w[2] = 0; nodes[i].w[4] = 0; cmds[i].w[0] = VT_DEAD; }

/* a walk like the last loop of 0x412600: returns the count of nodes visited, -1 when a node with next 0 / a cycle / a dead command is met (the crash) */
static int walk(int *seen)
{
    int n = 0;
    for (unsigned c = CH_RD(MGR + 0x38); c != ENDN; c = CH_RD(c + 8)) {
        if (!c || n > 40) return -1;
        unsigned cmd = CH_RD(c + 0x10);
        if (!cmd || CH_RD(cmd) != VT_LIVE) return -1;
        if (seen) seen[cmd_index(cmd)]++;
        n++;
    }
    return n;
}

/* the 0.2.8 put-back, kept here as the reference of the bug */
static void old_restore(unsigned m, unsigned n, const cmdh_rec *h)
{
    for (unsigned k = n; k-- > 0;) {
        if (h[k].prev) CH_WR(h[k].prev + 8, h[k].node); else CH_WR(m + 0x38, h[k].node);
    }
}

static int dec(unsigned c, void *x) { (void)x; return cmd_index(c) < 3; }
static int hide_odd(unsigned cmd, void *ctx) { (void)ctx; return (cmd_index(cmd) & 1) == 1; }   /* the commands 1, 3, 5 ... belong to the other human */

static void scenario(const char *name, int use_new, int sc)
{
    /* priorities: the order the list had at the last sort; then the engine's priorities CHANGE before the call (distances changed) */
    int prio[6] = {50, 40, 30, 20, 10, 5};
    build(6, prio);
    cmdh_rec h[24];
    unsigned n = cmdh_hide(MGR, hide_odd, NULL, h, 24);
    /* visible now: 0 2 4 */
    if (sc == 0) { cmds[4].w[6] = 99; }                 /* the priorities of the visible commands change: the sort reorders them (4 0 2) */
    if (sc == 1) { engine_sort(); engine_destroy_linked(2); }   /* a visible command (2) is destroyed in the call (the picked up item), the hidden one after it (3) loses its predecessor */
    if (sc == 2) { engine_destroy_hidden(3); }          /* a hidden command is destroyed meanwhile */
    if (sc == 3) { cmds[0].w[6] = 1; cmds[2].w[6] = 2; cmds[4].w[6] = 3; }   /* reversed order */
    if (sc == 0 || sc == 3) engine_sort();
    if (use_new) cmdh_restore(MGR, n, h); else old_restore(MGR, n, h);
    int seen[16] = {0};
    int w = walk(seen);
    char msg[160];
    int ok = w >= 0;
    int live = 6;
    if (sc == 1) live = 5;       /* command 2 is gone */
    if (sc == 2) live = 5;       /* command 3 is gone */
    if (ok) {
        int want = live;
        ok = (w == want);
        for (int i = 0; i < 6 && ok; i++) {
            int gone = (sc == 1 && i == 2) || (sc == 2 && i == 3);
            if (seen[i] != (gone ? 0 : 1)) ok = 0;   /* every live command exactly once */
        }
    }
    snprintf(msg, sizeof msg, "%s: %s scenario %d (walk %d)", name, use_new ? "NEW" : "OLD", sc, w);
    if (use_new) CHECK(ok, msg);
    else { checks++; printf("%s   %s\n", ok ? "(old code survived)" : "(old code broken, as expected)", msg); }
}

int main(void)
{
    const char *nm[4] = {"sorted in the call", "visible command destroyed", "hidden command destroyed", "reversed by the sort"};
    for (int sc = 0; sc < 4; sc++) { scenario(nm[sc], 0, sc); scenario(nm[sc], 1, sc); }

    /* nothing hidden: untouched */
    {
        int prio[4] = {4, 3, 2, 1}; build(4, prio);
        cmdh_rec h[24]; unsigned n = cmdh_hide(MGR, hide_odd, NULL, h, 24);
        cmdh_restore(MGR, n, h);
        int seen[16] = {0};
        CHECK(n == 2 && walk(seen) == 4 && NEXT(0) == NODE(1) && NEXT(1) == NODE(2), "no engine change: the old places are restored exactly");
    }
    /* a run of consecutive hidden nodes at the head: order kept */
    {
        int prio[5] = {5, 4, 3, 2, 1}; build(5, prio);
        unsigned n; cmdh_rec h[24];
        /* hide 0,1,2 (not 3, 4): decide by index < 3 */
        n = cmdh_hide(MGR, dec, NULL, h, 24);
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
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
