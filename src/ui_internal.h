/*
 * ui_internal.h - what the ui*.c files share: constants, types, the
 * state defined in ui.c and the functions one part calls in another.
 * Not part of the public interface (that is ui.h); everything else
 * stays static in its own file.
 */
#ifndef MTOP_UI_INTERNAL_H
#define MTOP_UI_INTERNAL_H

#include "ui.h"
#include "timeline.h"

#include <errno.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "canvas.h"
#include "columns.h"
#include "format.h"
#include "glyphs.h"
#include "guard.h"
#include "keys.h"
#include "layout.h"
#include "marks.h"
#include "panel.h"
#include "procinfo.h"
#include "profile.h"
#include "setup.h"
#include "sysstats.h"
#include "sigtab.h"
#include "theme.h"
#include "tree.h"
#include "util.h"
#include "view.h"
#include "watch.h"

/* ---- shared constants and types ---- */

#define MSG_SECONDS   4.0

enum { MODE_LIST, MODE_FILTER, MODE_MENU, MODE_HELP, MODE_FORM };

/* the rule form (R, a) and the ttl prompt (D) */
enum { FORM_RULE, FORM_TTL };

/* "Remove rule N?" waiting for y/N (the text guards against the rules
 * having changed in between) */
enum { ASK_RULE, ASK_PROFILE_SAVE, ASK_PROFILE_DELETE };

/* pop-up menus */
#define MENU_MAX 256

enum { MENU_USER, MENU_SORT, MENU_SIGNAL, MENU_GUARDS, MENU_GUARD_ACT,
       MENU_PROFILE };

typedef struct {
    char label[64];
    long long value;            /* uid (-1 = all), column index or signal */
    int mark;                   /* current choice                 */
} menu_item_t;

enum { SK_LAYOUT, SK_COLUMNS, SK_SORT, SK_THEME, SK_DELAY, SK_TREE,
       SK_CMDLINE, SK_KTHREADS, SK_THREADS, SK_MOUSE, SK_ASCII, SK_COUNT };

#define CLI_KEEP_MAX 4

/* bottom bar items of the last frame, for clicks */
typedef struct {
    int x0, x1;
    const keybind_t *b;
} hit_t;

#define MAX_HITS 24

/* ---- shared state, defined in ui.c ---- */

extern term_buf_t g_out;       /* one frame, reused; grows as needed */
extern int g_batch;
extern int g_cols, g_rows;
extern int g_focus;            /* focused panel index                */
extern const snapshot_t *g_last; /* last snapshot seen, for layout    */
extern int g_paused;
extern char g_msg[256];
extern double g_msg_time;
extern double g_delay_shown;

/* A signal waiting for y/N: to one process, or to every mark (multi). */
struct ui_confirm {
    int active;
    int sig;
    int multi;
    int pid;
    unsigned long long starttime;
    char comm[64];
};
extern struct ui_confirm g_confirm;

extern int g_tree;              /* tree view (t) */
extern int g_threads;           /* one row per thread (H) */
extern int g_detail_prev;       /* focus before the detail overlay opened */
extern int g_mode;
extern char g_edit[GUARD_TEXT_MAX];
extern int g_elen, g_ecur, g_ecap;

struct ui_form {
    int kind;
    int pid;                    /* R: the process; 0 = typed from scratch */
    int multi;                  /* one rule per mark                      */
    unsigned long long rss;
    int tmpl;                   /* last template shown, -1 = none         */
    int ok;                     /* the text parses                        */
    char title[96];
    char err[160];
};
extern struct ui_form g_form;

struct ui_ask {
    int active;
    int kind;                   /* ASK_*                                  */
    int idx;
    int unselect;               /* delete: mtoprc's "profile =" names it  */
    char text[GUARD_TEXT_MAX];  /* the rule, or the profile name          */
};
extern struct ui_ask g_ask;

extern double g_guard_ttl;
extern int g_child_pid, g_child_running;

struct ui_menu {
    int kind;
    const char *title;
    char title_buf[80];
    menu_item_t items[MENU_MAX];
    int n, sel, scroll;
    char jump[16];              /* type-ahead prefix */
    int jlen;
    double jtime;
    rect_t box;                 /* geometry of the last draw */
    int rows;
};
extern struct ui_menu g_menu;

extern char g_pnames[PROFILE_LIST_MAX][PROFILE_NAME_MAX];
extern int g_help_scroll, g_help_rows, g_help_total;
extern char g_cfg_file[512];    /* --config FILE, "" = default location */
extern char g_base[SK_COUNT][512];
extern char g_color_base[ROLE_COUNT][64];
extern int g_drag_node;
extern config_t g_applied;
extern char g_base_profile[PROFILE_NAME_MAX];

struct ui_cli_keep { char key[16]; char value[32]; };
extern struct ui_cli_keep g_cli_keep[CLI_KEEP_MAX];

extern int g_ncli_keep;
extern double *g_delayp;        /* the loop's delay, during a key        */
extern hit_t g_hits[MAX_HITS];
extern int g_nhits;

/* ---- ui.c ---- */
void color_value(int role, char *buf, size_t n);
int act_marks(void);
const char *sig_label(int sig, char *buf, size_t n);
void send_signal(int sig, int multi, int pid,
                 unsigned long long starttime, const char *comm);
void ask_signal(int sig, int multi, const proc_t *q);
int focusable(int i);
int apply_look(const config_t *cfg, int batch, int live,
               char *err, size_t errcap);
void reset_base(void);
rect_t layout_area(void);
void refilter(const snapshot_t *s);
int panel_key(const snapshot_t *s, int key);
void set_delay(double *delay, double d);
int list_action(const snapshot_t *s, const keybind_t *b, int key,
                double *delay);

/* ---- ui_batch.c ---- */
void draw_batch(const snapshot_t *s);

/* ---- ui_draw.c ---- */
void draw_too_small(void);
void draw_box(rect_t r, const char *title);
void draw_field(int x, int y, int fw, style_t st);
int detail_focused(void);
void draw_status(void);

/* ---- ui_menu.c ---- */
void menu_add(const char *label, long long value, int mark);
void menu_users(const snapshot_t *s);
void open_menu(const snapshot_t *s, int kind);
int menu_accept(const snapshot_t *s);
void menu_move(int delta);
int menu_key(const snapshot_t *s, int key);
void draw_menu(void);

/* ---- ui_help.c ---- */
void draw_help(void);
void help_scroll(int delta);

/* ---- ui_guard.c ---- */
void form_validate(void);
void form_template(int dir);
void form_accept(void);
void draw_form(void);
void ask_answer(int yes);
void remote_actions(int pid);
void remote_act(int what);

/* ---- ui_detail.c ---- */
void detail_from_focus(const snapshot_t *s);
void sel_threads_to_procs(const snapshot_t *s);
int toggle_threads(const snapshot_t *s);

/* ---- ui_edit.c ---- */
void edit_set(const char *text);
int filter_action(const snapshot_t *s, int action, int key);
int filter_key(const snapshot_t *s, int key);
int form_action(int action, int key);
int form_key(int key);

/* ---- ui_mouse.c ---- */
int handle_mouse(const snapshot_t *s, const term_mouse_t *m,
                 double *delay);

/* ---- ui_save.c ---- */
void save_value(int k, char *buf, size_t n);
void profile_answer(int yes);
void menu_profiles(void);

#endif
