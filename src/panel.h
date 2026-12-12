/*
 * panel.h - the common interface of everything that draws. A panel is a
 * leaf of the layout tree; the layout gives it a rectangle, draws its title
 * rule and, if the rectangle is big enough, calls draw() with the area under
 * the title.
 */
#ifndef MTOP_PANEL_H
#define MTOP_PANEL_H

#include <stddef.h>

#include "canvas.h"
#include "columns.h"
#include "snapshot.h"
#include "term.h"

/* Two left clicks on the same row within this many seconds = Enter. */
#define DOUBLE_CLICK_S 0.400

typedef struct panel panel_t;

typedef struct {
    const char *name;       /* layout name: "cpu", "procs"...            */
    const char *title;      /* shown in the title rule                   */
    int focusable;
    int titled;             /* has a title rule on its first row         */
    int min_w, min_h;       /* below this it folds to its title row      */

    /* Comfortable height (title included) for a width; NULL = min_h. */
    int (*pref_h)(panel_t *p, const snapshot_t *s, int w);
    /* PROC_NEED_* flags for what it shows now; NULL = none. */
    unsigned (*needs)(panel_t *p);
    /* Draw into r (the area under the title). */
    void (*draw)(panel_t *p, const snapshot_t *s, rect_t r, int focused);
    /* Text for the right end of the title rule; NULL = none. */
    void (*info)(panel_t *p, const snapshot_t *s, char *buf, size_t n);
    /* Handle a key while focused: UI_REQ_* flags, or -1 if not handled. */
    int (*key)(panel_t *p, const snapshot_t *s, int key);
    /* A new snapshot arrived (keep selections valid); NULL = nothing. */
    void (*refreshed)(panel_t *p, const snapshot_t *s);
    /* Mouse press or wheel inside the panel (title row included):
     * UI_REQ_* flags; NULL = ignored. */
    int (*mouse)(panel_t *p, const snapshot_t *s, const term_mouse_t *m);
    /* Title that depends on the state ("Threads"); NULL or a NULL result
     * = title. */
    const char *(*dyn_title)(panel_t *p);
} panel_ops_t;

struct panel {
    const panel_ops_t *ops;
    rect_t rect;            /* whole area, title row included            */
    int folded;             /* last draw only had room for the title     */

    /* state used by some panel kinds */
    int sel_pid;            /* procs: selected process                   */
    int scroll;             /* procs: first visible row                  */
    int page;               /* procs: visible rows                       */
    int nvis;               /* procs: visible columns                    */
    int vis[COL_MAX];
    int colx[COL_MAX];      /* procs: x and width of each visible column */
    int colw[COL_MAX];
    int hdr_y;              /* procs: column header row (-1 = none)      */
    int hidden;             /* cpu: cores that did not fit              */
    int gutter;             /* procs: mark/watch column shown (0 or 1)   */
    /* watch: blocks of the last draw, for clicks */
    int blk_first, blk_count, blk_h, blk_y;
    /* guard: selected rule, log scrolled up by log_off lines from the
     * newest, and where the last draw put the rule rows */
    int sel_rule, log_off, log_rows;
    int rule_first, rule_rows, rule_y;
    /* phase 6 system panels */
    int metric;             /* graph: hist metric id (-1 = none)         */
    int list_y;             /* disk, net, temp, cgroups: first list row  */
    double peak, peak_t;    /* net: recent top rate and when it decayed  */
    char sel_name[64];      /* cgroups: name of the selected row         */
    char title[32];         /* graph: "Graph: net.rx"                    */
};

/* Look up a panel kind by name (len bytes). NULL if unknown. */
const panel_ops_t *panel_find(const char *name, size_t len);

/* Space-separated list of the panel names, for error messages. */
const char *panel_names(void);

/* Panel kinds (panel_*.c). */
extern const panel_ops_t PANEL_HEADER, PANEL_CPU, PANEL_MEM, PANEL_TOPMEM,
                         PANEL_PROCS, PANEL_WATCH, PANEL_GUARD, PANEL_DETAIL,
                         PANEL_DISK, PANEL_NET, PANEL_PSI, PANEL_TEMP,
                         PANEL_CGROUPS, PANEL_GRAPH, PANEL_GPU;

/*
 * Graph panel (panel_graph.c): show history metric id (hist_find()) in p,
 * or none with -1. Keeps hist_enable()/hist_disable() balanced: the old
 * metric is released and the new one enabled, so every graph panel holds
 * exactly one enable while it shows a metric. The layout calls it when it
 * creates graph panels and with -1 before it drops them.
 */
void graph_attach(panel_t *p, int id);

/* Cgroups panel (panel_stats.c): Enter on the selected row. */
void cgroups_enter(panel_t *p, const snapshot_t *s);

/* Services the UI gives panels (ui.c). */
void ui_message(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/*
 * Process actions on q, or on every marked process when there are marks
 * (then q may be NULL). Signals ask for confirmation first; the menu
 * (F9) is its own confirmation for a single process.
 */
void ui_ask_kill(const proc_t *q);
void ui_signal_menu(const proc_t *q);
/* Nice one step: delta -1 or +1. Returns UI_REQ_* flags. */
int ui_renice(const snapshot_t *s, const proc_t *q, int delta);

/* Tree view (t) is on (never while threads are shown). */
int ui_tree_mode(void);

/* One row per thread (H, -H). */
int ui_threads_mode(void);

/*
 * Process detail (Enter, phase 5). ui_detail_open() shows q (in thread
 * mode, the process that owns the thread) in the layout's detail panel,
 * or over a process list when the layout has none, and focuses it there.
 * ui_detail_close() closes it and gives the focus back.
 */
void ui_detail_open(const snapshot_t *s, const proc_t *q);
void ui_detail_close(void);

/*
 * While on, the process actions (ui_ask_kill, ui_signal_menu, ui_renice,
 * ui_rule_form) act on the given process alone even when there are marks:
 * the detail panel uses it around its calls.
 */
void ui_act_single(int on);

/* Followed process (f): pid, or -1. */
int ui_follow_pid(void);
void ui_follow(const proc_t *q);        /* q NULL or the same: release */
void ui_follow_release(const char *why);

/* Select pid in every process list (watch panel clicks). Returns 1 if it
 * is in a list, 0 if hidden (filter, collapsed). */
int ui_select_pid(const snapshot_t *s, int pid);

/*
 * Guard services (ui.c). The rule form: for q (prefilled "pid:N rss > ...",
 * one rule per mark when there are marks) or empty with q NULL. Removing
 * a rule asks first. D (detach) asks for the ttl; g opens the list of
 * background guards.
 */
void ui_rule_form(const proc_t *q);
void ui_guard_ask_remove(int i);
void ui_guard_detach_prompt(void);
void ui_guard_remote_menu(void);
/* Launched test (mtop ... -- CMD): its pid (0 = none), whether it is still
 * running, and the exit summary once it has ended ("" before). */
int ui_guard_child(int *running, const char **summary);

/* Guard panel helpers (panel_guard.c). A hash of everything the guard
 * panel would show at time now, so the loop only redraws on a change. */
unsigned long guard_panel_signature(double now);
/* Select rule i in every guard panel (after adding one). */
void guard_panel_select(int i);

/*
 * Detail panel state (panel_detail.c). One process at a time, shared by
 * every detail panel. detail_show() opens (pid, starttime) (tid: thread to
 * highlight, 0 = none) and returns -1 only when memory is short;
 * detail_refresh() re-reads it after every collection; detail_hide()
 * frees it. detail_pid() is -1 while nothing is shown.
 */
int detail_show(const snapshot_t *s, int pid, unsigned long long starttime,
                int tid);
void detail_refresh(const snapshot_t *s);
void detail_hide(void);
int detail_pid(void);
unsigned long long detail_starttime(void);
void detail_toggle_env(void);

/* procs panel helpers shared with the batch output (panel_procs.c). */
size_t procs_rows(void);                         /* tree or view rows */
const proc_t *procs_row(const snapshot_t *s, size_t i);
int procs_row_of(const snapshot_t *s, int pid);   /* -1 if not shown    */
/* Tree prefix of row i ("│  ├─ "), "" outside tree mode. maxw > 0 limits
 * it to about that many cells by leaving out the outermost levels. */
const char *procs_tree_prefix(size_t i, int maxw, char *buf, size_t n);

#endif /* MTOP_PANEL_H */
