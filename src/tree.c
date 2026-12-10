/*
 * tree.c - depth-first order over the filtered process view.
 *
 * The view is the only input: its order defines the sibling order, so the
 * tree follows whatever the selected sort column produced. A process whose
 * parent is not in the view, whose ppid is 0, or whose ppid is itself is a
 * root. Broken data (a ppid cycle) is handled by emitting every process at
 * most once and letting any node that no root reaches start a fallback root.
 *
 * All arrays grow on demand and are reused across builds; a steady state does
 * not allocate. Collapse state is kept away from the per-frame arrays, keyed
 * by (pid, starttime), so a recycled PID starts open.
 */
#include <stdlib.h>
#include <string.h>

#include "tree.h"
#include "view.h"

typedef struct {
    int pid;
    int ppid;
    int tgid;                   /* owner process of a thread entry, else
                                   0 or pid                              */
    unsigned long long starttime;
    size_t vidx;                /* index for view_get()                  */
    int parent;                 /* node index, -1 for a root             */
    int first_child;
    int last_child;
    int next_sib;
} tnode_t;

typedef struct {
    int node;
    int next_child;             /* -2 = row not emitted yet              */
    unsigned depth;             /* real depth, shown clamped             */
    unsigned long long cont;
    unsigned char last;
} frame_t;

typedef struct {
    int pid;
    unsigned long long starttime;
} collapse_t;

static tnode_t *g_nodes;
static size_t g_nnode, g_capnode;

static int *g_hash;             /* node index + 1, 0 = empty             */
static size_t g_hashcap;

static unsigned char *g_seen;
static size_t g_capseen;

static frame_t *g_stack;
static size_t g_capstack;

static int *g_roots;
static size_t g_nroots, g_caproots;

static tree_row_t *g_rows;
static size_t g_nrows, g_caprows;

static collapse_t *g_coll;
static size_t g_ncoll, g_capcoll;

/* ------------------------------------------------------------------ */
/* growth helpers                                                      */
/* ------------------------------------------------------------------ */

static int grow(void **ptr, size_t *cap, size_t need, size_t elem)
{
    size_t c;
    void *p;

    if (need <= *cap)
        return 0;
    c = *cap ? *cap : 64;
    while (c < need) {
        if (c > (size_t)-1 / 2) {
            c = need;
            break;
        }
        c *= 2;
    }
    if (elem != 0 && c > (size_t)-1 / elem)
        return -1;
    p = realloc(*ptr, c * elem);
    if (!p)
        return -1;
    *ptr = p;
    *cap = c;
    return 0;
}

static int ensure_nodes(size_t n)
{
    return grow((void **)&g_nodes, &g_capnode, n, sizeof *g_nodes);
}

static int ensure_seen(size_t n)
{
    return grow((void **)&g_seen, &g_capseen, n, sizeof *g_seen);
}

static int ensure_stack(size_t n)
{
    return grow((void **)&g_stack, &g_capstack, n, sizeof *g_stack);
}

static int ensure_roots(size_t n)
{
    return grow((void **)&g_roots, &g_caproots, n, sizeof *g_roots);
}

static int ensure_rows(size_t n)
{
    return grow((void **)&g_rows, &g_caprows, n, sizeof *g_rows);
}

/* ------------------------------------------------------------------ */
/* pid -> node map (open addressing, power-of-two size)               */
/* ------------------------------------------------------------------ */

static size_t pid_slot(int pid, size_t cap)
{
    unsigned x = (unsigned)pid;

    x *= 2654435761u;
    return (size_t)x & (cap - 1);
}

static int ensure_hash(size_t n)
{
    size_t need, cap;
    int *p;

    if (n > (size_t)-1 / 2)
        return -1;
    need = n ? n * 2 : 1;
    cap = g_hashcap ? g_hashcap : 64;
    while (cap < need) {
        if (cap > (size_t)-1 / 2)
            return -1;
        cap *= 2;
    }
    if (cap != g_hashcap) {
        p = realloc(g_hash, cap * sizeof *p);
        if (!p)
            return -1;
        g_hash = p;
        g_hashcap = cap;
    }
    memset(g_hash, 0, g_hashcap * sizeof *g_hash);
    return 0;
}

static void hash_insert(int node)
{
    size_t mask = g_hashcap - 1;
    size_t i = pid_slot(g_nodes[node].pid, g_hashcap);

    while (g_hash[i])
        i = (i + 1) & mask;
    g_hash[i] = node + 1;
}

static int node_find(int pid)
{
    size_t mask, i, start;

    if (g_hashcap == 0 || g_hash == NULL)
        return -1;
    mask = g_hashcap - 1;
    i = pid_slot(pid, g_hashcap);
    start = i;
    while (g_hash[i]) {
        int node = g_hash[i] - 1;

        if (g_nodes[node].pid == pid)
            return node;
        i = (i + 1) & mask;
        if (i == start)
            break;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* collapse set, keyed by (pid, starttime)                             */
/* ------------------------------------------------------------------ */

static int collapse_find(int pid, unsigned long long starttime)
{
    size_t i;

    for (i = 0; i < g_ncoll; i++)
        if (g_coll[i].pid == pid && g_coll[i].starttime == starttime)
            return (int)i;
    return -1;
}

void tree_set_collapsed(int pid, unsigned long long starttime, int on)
{
    int i = collapse_find(pid, starttime);

    if (on) {
        if (i >= 0)
            return;
        if (grow((void **)&g_coll, &g_capcoll, g_ncoll + 1,
                 sizeof *g_coll) != 0)
            return;
        g_coll[g_ncoll].pid = pid;
        g_coll[g_ncoll].starttime = starttime;
        g_ncoll++;
    } else if (i >= 0) {
        g_coll[i] = g_coll[--g_ncoll];
    }
}

int tree_is_collapsed(int pid, unsigned long long starttime)
{
    return collapse_find(pid, starttime) >= 0;
}

void tree_expand_all(void)
{
    g_ncoll = 0;
}

/* ------------------------------------------------------------------ */
/* build                                                               */
/* ------------------------------------------------------------------ */

/* Mark every node reachable from root (no rows emitted yet). */
static void mark_from(int root)
{
    size_t sp = 0;

    g_seen[root] = 1;
    g_stack[sp].node = root;
    g_stack[sp].next_child = g_nodes[root].first_child;
    sp++;
    while (sp > 0) {
        frame_t *f = &g_stack[sp - 1];
        int child = f->next_child;

        if (child < 0) {
            sp--;
            continue;
        }
        f->next_child = g_nodes[child].next_sib;
        if (!g_seen[child]) {
            g_seen[child] = 1;
            g_stack[sp].node = child;
            g_stack[sp].next_child = g_nodes[child].first_child;
            sp++;
        }
    }
}

static void emit_from(int root, int root_last)
{
    size_t sp = 0;

    g_seen[root] = 1;
    g_stack[sp].node = root;
    g_stack[sp].next_child = -2;
    g_stack[sp].depth = 0;
    g_stack[sp].cont = 0;
    g_stack[sp].last = (unsigned char)(root_last != 0);
    sp++;

    while (sp > 0) {
        frame_t *f = &g_stack[sp - 1];

        if (f->next_child == -2) {
            const tnode_t *t = &g_nodes[f->node];
            tree_row_t *r = &g_rows[g_nrows++];

            r->vidx = t->vidx;
            r->depth = (unsigned short)(f->depth < TREE_DEPTH_MAX
                                            ? f->depth
                                            : TREE_DEPTH_MAX - 1);
            r->last = f->last;
            r->has_kids = t->first_child >= 0;
            r->collapsed =
                (unsigned char)(collapse_find(t->pid, t->starttime) >= 0);
            r->cont = f->cont;

            f->next_child = t->first_child;
            if (r->collapsed)
                f->next_child = -1;     /* children stay hidden */
            continue;
        }

        {
            int child = f->next_child;

            if (child < 0) {
                sp--;
                continue;
            }
            f->next_child = g_nodes[child].next_sib;
            if (g_seen[child])
                continue;               /* cycle guard: visit once */
            g_seen[child] = 1;
            {
                unsigned depth = f->depth + 1;
                unsigned shown = depth < TREE_DEPTH_MAX
                                     ? depth : TREE_DEPTH_MAX - 1;
                unsigned long long cont = f->cont;
                int last = g_nodes[child].next_sib < 0;

                if (shown > 0) {
                    /* bit d: the ancestor at depth d+1 has siblings below */
                    unsigned long long bit = 1ULL << (shown - 1);

                    cont &= ~bit;
                    if (!last)
                        cont |= bit;
                }
                g_stack[sp].node = child;
                g_stack[sp].next_child = -2;
                g_stack[sp].depth = depth;
                g_stack[sp].cont = cont;
                g_stack[sp].last = (unsigned char)last;
                sp++;
            }
        }
    }
}

void tree_build(const snapshot_t *s)
{
    size_t i, n;

    g_nrows = 0;
    g_nroots = 0;
    if (!s)
        return;

    n = view_count();
    if (n == 0) {
        g_nnode = 0;
        g_ncoll = 0;                /* nothing is present any more */
        return;
    }
    if (ensure_nodes(n) != 0 || ensure_hash(n) != 0 ||
        ensure_seen(n) != 0 || ensure_stack(n) != 0 ||
        ensure_roots(n) != 0 || ensure_rows(n) != 0)
        return;

    /* 1. Snapshot the view and index it by pid. */
    g_nnode = 0;
    for (i = 0; i < n; i++) {
        const proc_t *p = view_get(s, i);
        tnode_t *t;

        if (!p)
            break;
        t = &g_nodes[g_nnode];
        t->pid = p->pid;
        t->ppid = p->ppid;
        t->tgid = p->tgid;
        t->starttime = p->starttime;
        t->vidx = i;
        t->parent = -1;
        t->first_child = -1;
        t->last_child = -1;
        t->next_sib = -1;
        hash_insert((int)g_nnode);
        g_nnode++;
    }
    if (g_nnode == 0) {
        g_ncoll = 0;
        return;
    }

    /* 2. Forget collapse entries whose process is gone or recycled. */
    for (i = 0; i < g_ncoll; ) {
        int node = node_find(g_coll[i].pid);

        if (node < 0 || g_nodes[node].starttime != g_coll[i].starttime)
            g_coll[i] = g_coll[--g_ncoll];
        else
            i++;
    }

    /*
     * 3. Resolve parents; unknown, self and ppid 0 make a root. A thread
     * entry (thread mode: tgid != pid) hangs under its process; its ppid
     * is the process's parent, which would make it a sibling instead.
     */
    for (i = 0; i < g_nnode; i++) {
        tnode_t *t = &g_nodes[i];
        int parent;

        if (t->tgid > 0 && t->tgid != t->pid) {
            parent = node_find(t->tgid);
            if (parent >= 0 && parent != (int)i) {
                t->parent = parent;
                continue;
            }
        }
        if (t->ppid == 0 || t->ppid == t->pid)
            continue;
        parent = node_find(t->ppid);
        if (parent < 0 || parent == (int)i)
            continue;
        t->parent = parent;
    }

    /* 4. Child lists, appended in view order: a process's own threads
     * first, then its child processes. */
    for (i = 0; i < 2 * g_nnode; i++) {
        tnode_t *t = &g_nodes[i % g_nnode];
        tnode_t *parent;
        int thread;

        if (t->parent < 0)
            continue;
        parent = &g_nodes[t->parent];
        thread = t->tgid > 0 && t->tgid != t->pid && parent->pid == t->tgid;
        if (thread != (i < g_nnode))
            continue;
        if (parent->first_child < 0)
            parent->first_child = (int)(i % g_nnode);
        else
            g_nodes[parent->last_child].next_sib = (int)(i % g_nnode);
        parent->last_child = (int)(i % g_nnode);
    }

    /*
     * 5. Real roots, then any node a cycle kept out of every root's subtree.
     * A first pass marks reachability so the fallback roots are known before
     * rows (and their "last root" bit) are emitted.
     */
    for (i = 0; i < g_nnode; i++)
        if (g_nodes[i].parent < 0)
            g_roots[g_nroots++] = (int)i;
    memset(g_seen, 0, g_nnode);
    for (i = 0; i < g_nroots; i++)
        if (!g_seen[g_roots[i]])
            mark_from(g_roots[i]);
    for (i = 0; i < g_nnode; i++)
        if (!g_seen[i]) {
            /* A cycle kept this one away from every real root: start it. */
            g_roots[g_nroots++] = (int)i;
            mark_from((int)i);
        }

    /* 6. Emit the depth-first order. */
    memset(g_seen, 0, g_nnode);
    for (i = 0; i < g_nroots; i++)
        if (!g_seen[g_roots[i]])
            emit_from(g_roots[i], i + 1 == g_nroots);
}

size_t tree_count(void)
{
    return g_nrows;
}

const tree_row_t *tree_row(size_t i)
{
    return i < g_nrows ? &g_rows[i] : NULL;
}

int tree_find_pid(const snapshot_t *s, int pid)
{
    size_t i;

    for (i = 0; i < g_nrows; i++) {
        const proc_t *p = view_get(s, g_rows[i].vidx);

        if (p && p->pid == pid)
            return (int)i;
    }
    return -1;
}

void tree_free(void)
{
    free(g_nodes);
    g_nodes = NULL;
    g_nnode = g_capnode = 0;

    free(g_hash);
    g_hash = NULL;
    g_hashcap = 0;

    free(g_seen);
    g_seen = NULL;
    g_capseen = 0;

    free(g_stack);
    g_stack = NULL;
    g_capstack = 0;

    free(g_roots);
    g_roots = NULL;
    g_nroots = g_caproots = 0;

    free(g_rows);
    g_rows = NULL;
    g_nrows = g_caprows = 0;

    free(g_coll);
    g_coll = NULL;
    g_ncoll = g_capcoll = 0;
}
