/*
 * elist1.h - rel036 (tester crash in 3-1, issue #3, log of 2026-12-14): the game's per-unit list of nearby enemies (pure logic, tests\test_elist1.c).
 *
 * Every uPlayer unit (class chain of the player classes, size 0x1760) owns a circular doubly linked list at unit + 0x15C8: the list object (vtable 0x100EBC8), a sentinel node at
 * unit + 0x15CC (vtable 0xFEAC00, prev +0x15D0, next +0x15D4) and the list's "end" word at +0x15D8 (= the sentinel). The nodes are NOT allocated: every enemy carries one of its own at
 * enemy + 0x1050 (vtable 0xFEAC00-like node, prev +4, next +8, owner +0x10 = the enemy). The per-frame update of a player (0x6C5930, called through 0x6C5E60) walks the global enemy
 * list (0x6BED90), asks 0x6BB710 whether the enemy is near and visible (it refuses an enemy that is already in the player's OWN list) and inserts the enemy's node into the list sorted
 * by the distance (0x6B35B0 -> 0x6A70D0 = list.h line 0x2B3: `ASSERT(value->prev == 0)`, `ASSERT(value->next == 0)`; the assertion routine writes to address 0 = exe+1396).
 * The list is emptied by 0x6B33A0 (erase of the whole range through 0x8AF920), which does its work ONLY for a unit of kind 1 (+0xE30 == 1, the human).
 *
 * So a node can sit in one list only, and a list of a unit that is not kind 1 is never emptied. The mod flips the kind of a unit (capture.c: the second human is taken as kind 1 and
 * given back as kind 2 when Hunk is parked, when the partner is switched off for Hunk, when the capture is released): a list that is full at that moment stays full for ever, and the
 * next human who finds the same enemy near (the story's partner, taken again) meets `value->prev != 0`: the tester's crash 1.9 s after the Hunk part of 3-1 ended (scene 31_06b, third
 * replay, the partner at 13 %: node 25485fe0 = enemy 25484f90 + 0x1050, list 252940fc = the partner's unit 25292b30 + 0x15CC).
 * Fix 1: the list of a unit is emptied (the engine's own erase) before its kind goes back to 2. Fix 2 (net): an insert of a node that is still linked is skipped, not asserted.
 */
#ifndef EL1_H
#define EL1_H

#include <stdint.h>

#define EL1_LIST 0x15C8u        /* the list object in the unit */
#define EL1_SENT 0x15CCu        /* the sentinel node (vtable EL1_VT_SENT) */
#define EL1_PREV 0x15D0u        /* sentinel.prev = the last node (itself when empty) */
#define EL1_BEGIN 0x15D4u       /* sentinel.next = the first node (the sentinel itself when empty) */
#define EL1_END 0x15D8u         /* the end word: the sentinel's address */
#define EL1_VT_LIST 0x100EBC8u
#define EL1_VT_SENT 0xFEAC00u
#define EL1_NODE_IN_ENEMY 0x1050u   /* the enemy's own node */
#define EL1_MAX_NODES 1024u

/* memory reader: returns 1 and the word, or 0 when the address is not readable */
typedef struct {
    int (*rd)(void *ctx, uint32_t addr, uint32_t *out);
    void *ctx;
} el1_mem;

/* what a list looks like */
enum { EL1_EMPTY = 0, EL1_FULL = 1, EL1_BAD = 2 };

/* number of nodes of the unit's list (0 = empty); -1 = the structure is not what it must be (nothing is to be touched) */
static inline int el1_count(const el1_mem *m, uint32_t unit)
{
    uint32_t sent = unit + EL1_SENT, vt, begin, end, n = 0, p, nx;
    if (!m->rd(m->ctx, unit + EL1_LIST, &vt) || vt != EL1_VT_LIST)
        return -1;
    if (!m->rd(m->ctx, unit + EL1_BEGIN, &begin) || !m->rd(m->ctx, unit + EL1_END, &end) || end != sent)
        return -1;
    if (begin == sent)
        return 0;
    for (p = begin; p != sent; p = nx) {
        uint32_t prev;
        if (p < 0x10000u || !m->rd(m->ctx, p + 8u, &nx) || !m->rd(m->ctx, p + 4u, &prev) || prev == 0 || nx == 0)
            return -1;
        if (++n > EL1_MAX_NODES)
            return -1;
    }
    return (int)n;
}

/* the unit whose list holds the linked node: follow next until the sentinel (vtable EL1_VT_SENT whose address - EL1_SENT is a unit with a sane list); 0 = not found */
static inline uint32_t el1_holder(const el1_mem *m, uint32_t node)
{
    uint32_t p = node, i, vt, nx;
    for (i = 0; i <= EL1_MAX_NODES; i++) {
        if (p < 0x10000u || !m->rd(m->ctx, p + 8u, &nx))
            return 0;
        /* the sentinel is the only node of the ring whose vtable word is EL1_VT_SENT and which sits at unit + EL1_SENT; an enemy's own node has another vtable */
        if (m->rd(m->ctx, p, &vt) && vt == EL1_VT_SENT && p >= EL1_SENT + 0x10000u) {
            uint32_t unit = p - EL1_SENT, lv;
            if (m->rd(m->ctx, unit + EL1_LIST, &lv) && lv == EL1_VT_LIST)
                return unit;
        }
        if (nx == 0)
            return 0;
        p = nx;
    }
    return 0;
}

/* an insert of this node would trip the engine's assertion (value->prev == 0 and value->next == 0) */
static inline int el1_would_assert(uint32_t prev, uint32_t next) { return prev != 0 || next != 0; }

#endif
