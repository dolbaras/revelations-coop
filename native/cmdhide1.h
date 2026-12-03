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
 * 0.3.0 (tester's crash AccessViolation exe+11b60, read 0x10, esi = 0, Episode 2-1 end, 0.2.9 log): the list is DOUBLY linked (node +4 previous, +8 next; the head's previous is the container's own
 * node at m + 0x30 whose +8 is the head word m + 0x38): the engine's removal of a command (0x4130E0: finds the node, then prev.next = next, next.prev = prev, frees it) goes through the BACK links.
 * Hiding only the forward pointer left the successor's back link on the hidden node: a command destroyed in the call (the picked-up item) then wrote into the HIDDEN node and left the visible
 * predecessor pointing at the freed node; the "node put in front" line of the log was the symptom, the crash came a moment later when a walk met the freed node (next 0). Now hide and put-back keep BOTH
 * directions consistent at every moment.
 * The includer defines CH_RD(addr) -> unsigned, CH_WR(addr, value), CH_LOG(...) (printf-like) before including; tests define them over real 32-bit memory. */
#ifndef CMDHIDE1_H
#define CMDHIDE1_H

#define CH_NODE_PREV 4u
#define CH_NODE_NEXT 8u
#define CH_NODE_CMD 0x10u
#define CH_MGR_HEAD 0x38u
#define CH_MGR_END 0x3Cu

typedef struct {
    unsigned node, prev, nxt, cmd, vt, nvt;   /* the hidden node, its previous node (the container's own node at m + 0x30 for the head), its successor at the time, its payload command, that command's vtable, the node's own vtable */
} cmdh_rec;

typedef int (*cmdh_decide_fn)(unsigned cmd, void *ctx);   /* 1 = hide this command */

static volatile long cmdh_n_moved, cmdh_n_dropped;

/* hides what decide() says, at most `max` nodes, walking at most 64 nodes; returns the count; h[] is what cmdh_restore needs. The node keeps its own links (prev / next) for the put-back; its neighbours are
 * joined both ways, so that the engine's removal of a neighbour (which uses the back links) never touches the hidden node. */
static unsigned cmdh_hide(unsigned m, cmdh_decide_fn decide, void *ctx, cmdh_rec *h, unsigned max)
{
    unsigned n = 0, head = CH_RD(m + CH_MGR_HEAD), end = CH_RD(m + CH_MGR_END), cur = head;
    for (unsigned guard = 0; cur && cur != end && guard < 64 && n < max; guard++) {
        unsigned cmd = CH_RD(cur + CH_NODE_CMD), next = CH_RD(cur + CH_NODE_NEXT);
        if (cmd > 0x10000 && decide(cmd, ctx)) {
            unsigned prev = CH_RD(cur + CH_NODE_PREV);
            h[n].node = cur, h[n].prev = prev, h[n].nxt = next, h[n].cmd = cmd, h[n].vt = CH_RD(cmd), h[n].nvt = CH_RD(cur);
            n++;
            if (prev)
                CH_WR(prev + CH_NODE_NEXT, next);
            else
                CH_WR(m + CH_MGR_HEAD, next);
            if (next)
                CH_WR(next + CH_NODE_PREV, prev);
        }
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

/* the node a link points to must still be a plausible node of this manager's list: the end sentinel, the container's own node, or a node reachable from the head */
static int cmdh_node_ok(unsigned m, unsigned node)
{
    return node == CH_RD(m + CH_MGR_END) || node == m + 0x30u || cmdh_in_list(m, node);
}

/* puts the hidden nodes back, last first (so a run of consecutive hidden nodes is rebuilt in order); returns how many went to the front of the list instead of their old place.
 * Old place: only when the node's own links are as they were left, the neighbours still point at each other (prev.next == next, next.prev == prev) and both are alive in the list; the links of BOTH
 * neighbours are rewritten. Otherwise the node goes to the FRONT (its prev = the head's prev, next = the old head, the old head's prev = the node, the head word = the node): always consistent. */
static unsigned cmdh_restore(unsigned m, unsigned n, const cmdh_rec *h)
{
    unsigned moved = 0;
    for (unsigned k = n; k-- > 0;) {
        unsigned node = h[k].node;
        if (CH_RD(node + CH_NODE_CMD) != h[k].cmd || CH_RD(h[k].cmd) != h[k].vt || CH_RD(node) != h[k].nvt) {   /* the command was destroyed / the node reused during the call */
            if (++cmdh_n_dropped <= 6)
                CH_LOG("interact: hidden command %08x (node %08x) was destroyed during the action update: not put back", h[k].cmd, node);
            continue;
        }
        unsigned p = h[k].prev, s = h[k].nxt;
        unsigned at = p ? CH_RD(p + CH_NODE_NEXT) : CH_RD(m + CH_MGR_HEAD);
        int ok = CH_RD(node + CH_NODE_PREV) == p && CH_RD(node + CH_NODE_NEXT) == s && at == s && s && CH_RD(s + CH_NODE_PREV) == p && (!p || cmdh_node_ok(m, p)) && cmdh_node_ok(m, s);
        if (ok) {
            if (p)
                CH_WR(p + CH_NODE_NEXT, node);
            else
                CH_WR(m + CH_MGR_HEAD, node);
            CH_WR(s + CH_NODE_PREV, node);
        } else {
            unsigned head = CH_RD(m + CH_MGR_HEAD);
            CH_WR(node + CH_NODE_PREV, head ? CH_RD(head + CH_NODE_PREV) : 0);
            CH_WR(node + CH_NODE_NEXT, head);
            if (head)
                CH_WR(head + CH_NODE_PREV, node);
            CH_WR(m + CH_MGR_HEAD, node);
            moved++;
            if (++cmdh_n_moved <= 6)
                CH_LOG("interact: hidden command %08x (node %08x): the engine changed the list during the action update (sort / removal): node put in front", h[k].cmd, node);
        }
    }
    return moved;
}

#endif
