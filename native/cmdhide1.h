/* cmdhide1.h (rel029a): taking commands out of the action-command manager's list for the length of one update call, and putting them back safely.
 *
 * The manager (sActionCommand, update 0x412600) keeps its registered commands in a singly linked list: head [m + 0x38], end node [m + 0x3C], next [node + 8], command [node + 0x10]. The split-screen
 * interaction code (capture.c ia_act_call) runs that update once per frame for ONE human's context and hides the commands of the other human by moving the +8 pointer of the node before them.
 *
 * What the 0.2.8 code did wrong (issue #3, crash AccessViolation exe+13070 in 2-1): it put every hidden node back "after the node that was before it". But the update itself MERGE-SORTS that list by
 * priority (0x411270 relinks the +8 pointers) and a command can be destroyed inside the call, so after the call the remembered predecessor is no longer the predecessor (or it is gone): the node was
 * linked into the wrong place / written into a freed node, and a dead node (next 0, command destructed) stayed reachable; the last loop of 0x412600 then read [0 + 0x10].
 * Now every hidden node is recorded with what is needed to check the old place, and it is put back there only when everything is exactly as it was left; otherwise in front of the list (the next
 * update sorts again); a node whose command was destroyed in the call is not put back.
 *
 * The includer defines CH_RD(addr) -> unsigned, CH_WR(addr, value), CH_LOG(...) (printf-like) before including; tests define them over real 32-bit memory. */
#ifndef CMDHIDE1_H
#define CMDHIDE1_H

#define CH_NODE_NEXT 8u
#define CH_NODE_CMD 0x10u
#define CH_MGR_HEAD 0x38u
#define CH_MGR_END 0x3Cu

typedef struct {
    unsigned node, prev, nxt, cmd, vt;   /* the hidden node, the node before it (0 = the head), its successor at the time, its payload command, that command's vtable */
} cmdh_rec;

typedef int (*cmdh_decide_fn)(unsigned cmd, void *ctx);   /* 1 = hide this command */

static volatile long cmdh_n_moved, cmdh_n_dropped;

/* hides what decide() says, at most `max` nodes, walking at most 64 nodes; returns the count; h[] is what cmdh_restore needs */
static unsigned cmdh_hide(unsigned m, cmdh_decide_fn decide, void *ctx, cmdh_rec *h, unsigned max)
{
    unsigned n = 0, head = CH_RD(m + CH_MGR_HEAD), end = CH_RD(m + CH_MGR_END), prev = 0, cur = head;
    for (unsigned guard = 0; cur && cur != end && guard < 64 && n < max; guard++) {
        unsigned cmd = CH_RD(cur + CH_NODE_CMD), next = CH_RD(cur + CH_NODE_NEXT);
        if (cmd > 0x10000 && decide(cmd, ctx)) {
            h[n].node = cur, h[n].prev = prev, h[n].nxt = next, h[n].cmd = cmd, h[n].vt = CH_RD(cmd);
            n++;
            if (prev)
                CH_WR(prev + CH_NODE_NEXT, next);
            else
                CH_WR(m + CH_MGR_HEAD, next);
        } else
            prev = cur;
        cur = next;
    }
    return n;
}

/* is `node` reachable from the head of the manager's list (at most 96 steps)? */
static int cmdh_in_list(unsigned m, unsigned node)
{
    unsigned end = CH_RD(m + CH_MGR_END), cur = CH_RD(m + CH_MGR_HEAD);
    for (unsigned guard = 0; cur && cur != end && guard < 96; guard++, cur = CH_RD(cur + CH_NODE_NEXT))
        if (cur == node)
            return 1;
    return 0;
}

/* puts the hidden nodes back, last first (so a run of consecutive hidden nodes is rebuilt in order); returns how many went to the front of the list instead of their old place */
static unsigned cmdh_restore(unsigned m, unsigned n, const cmdh_rec *h)
{
    unsigned moved = 0;
    for (unsigned k = n; k-- > 0;) {
        unsigned node = h[k].node;
        if (CH_RD(node + CH_NODE_CMD) != h[k].cmd || CH_RD(h[k].cmd) != h[k].vt) {   /* the command was destroyed / the node reused during the call */
            if (++cmdh_n_dropped <= 6)
                CH_LOG("interact: hidden command %08x (node %08x) was destroyed during the action update: not put back", h[k].cmd, node);
            continue;
        }
        unsigned at = h[k].prev ? CH_RD(h[k].prev + CH_NODE_NEXT) : CH_RD(m + CH_MGR_HEAD);
        int ok = CH_RD(node + CH_NODE_NEXT) == h[k].nxt && at == h[k].nxt && (!h[k].prev || cmdh_in_list(m, h[k].prev));
        if (ok) {
            if (h[k].prev)
                CH_WR(h[k].prev + CH_NODE_NEXT, node);
            else
                CH_WR(m + CH_MGR_HEAD, node);
        } else {
            CH_WR(node + CH_NODE_NEXT, CH_RD(m + CH_MGR_HEAD));
            CH_WR(m + CH_MGR_HEAD, node);
            moved++;
            if (++cmdh_n_moved <= 6)
                CH_LOG("interact: hidden command %08x (node %08x): the engine changed the list during the action update (sort / removal): node put in front", h[k].cmd, node);
        }
    }
    return moved;
}

#endif
