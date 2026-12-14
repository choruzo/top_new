/*
 * keys.h - the key map: one table of (context, keys, action, help text,
 * bottom-bar label). The dispatcher in ui.c, the help screen and the
 * bottom bar are all generated from it, so a key is described in exactly
 * one place.
 */
#ifndef MTOP_KEYS_H
#define MTOP_KEYS_H

#include <stddef.h>

/* Where a binding applies. */
enum {
    KCTX_LIST,      /* normal screen (panels)            */
    KCTX_FILTER,    /* editing the / filter line         */
    KCTX_MENU,      /* a pop-up menu (user, sort)        */
    KCTX_HELP,      /* the help window                   */
    KCTX_FORM,      /* the rule form and the ttl prompt;
                       editing keys come from KCTX_FILTER  */
    KCTX_DETAIL,    /* the process detail has the focus;
                       other keys come from KCTX_LIST      */
    KCTX_SETUP,     /* the setup screen, any tab          */
    KCTX_SETUP_LAYOUT,  /* ... per tab; looked up before   */
    KCTX_SETUP_COLUMNS, /*     KCTX_SETUP                  */
    KCTX_SETUP_COLORS,
    KCTX_SETUP_GENERAL,
    KCTX_SETUP_PROFILES, /* 1.1 */
    KCTX_SETUP_LIST, /* a chooser or the size field inside it */
    KCTX_SETUP_COLOR /* the colour editor of the Colors tab   */
};

enum {
    A_NONE,
    /* list */
    A_QUIT, A_TIMELINE, A_HEALTH, A_HELP, A_FOCUS_NEXT, A_FOCUS_PREV,
    A_PANEL,                    /* handed to the focused panel */
    A_PROC,                     /* process action: the focused panel if it
                                   takes the key, else the process list */
    A_TREE, A_TREE_EXPAND, A_CLEAR_MARKS, A_FORGET_DEAD,
    A_FILTER, A_CLEAR, A_USER, A_CMDLINE, A_KTHREADS,
    A_SORT_MENU, A_SORT_PREV, A_SORT_NEXT, A_SORT_INVERT,
    A_SORT_CPU, A_SORT_MEM, A_SORT_TIME, A_SORT_PID,
    A_PAUSE, A_DELAY_UP, A_DELAY_DOWN, A_REDRAW, A_SUSPEND,
    A_GUARD_ADD, A_GUARD_DRY, A_GUARD_DETACH,
    A_DETAIL, A_DETAIL_ENV, A_DETAIL_CLOSE, A_THREADS,
    A_SETUP, A_SAVE, A_GROW,    /* phase 7 */
    A_PROFILE,                  /* 1.1: the quick profile menu */
    A_RESERVED,                 /* planned key: only a message */
    /* filter line */
    A_F_ACCEPT, A_F_CANCEL, A_F_BACKSPACE, A_F_DELETE, A_F_ERASE,
    A_F_ERASE_WORD, A_F_LEFT, A_F_RIGHT, A_F_HOME, A_F_END,
    /* menus */
    A_M_UP, A_M_DOWN, A_M_PGUP, A_M_PGDN, A_M_FIRST, A_M_LAST,
    A_M_ACCEPT, A_M_CLOSE,
    /* rule form / ttl prompt */
    A_E_ACCEPT, A_E_CANCEL, A_E_NEXT, A_E_PREV,
    /* help */
    A_H_UP, A_H_DOWN, A_H_PGUP, A_H_PGDN, A_H_FIRST, A_H_LAST,
    /* setup screen */
    A_S_CLOSE, A_S_TAB_NEXT, A_S_TAB_PREV, A_S_TAB,
    A_S_UP, A_S_DOWN, A_S_PGUP, A_S_PGDN, A_S_FIRST, A_S_LAST,
    A_S_SPLIT_H, A_S_SPLIT_V, A_S_KIND, A_S_REMOVE, A_S_SWAP,
    A_S_BIGGER, A_S_SMALLER, A_S_SIZE, A_S_PRESET, A_S_ENTER,
    A_S_TOGGLE, A_S_MOVE_UP, A_S_MOVE_DOWN, A_S_SORT,
    A_S_LESS, A_S_MORE, A_S_ACCEPT, A_S_CANCEL,
    A_S_P_NEW, A_S_P_SAVE,      /* 1.1: Profiles tab */
    /* colour editor */
    A_C_ACCEPT, A_C_CANCEL, A_C_UP, A_C_DOWN, A_C_SECTION,
    A_C_LESS, A_C_MORE, A_C_LESS16, A_C_MORE16, A_C_TOGGLE, A_C_HEX,
    A_C_BOLD, A_C_DIM, A_C_REVERSE, A_C_RESET
};

#define KEYS_PER_BIND 4

typedef struct {
    unsigned char ctx;          /* KCTX_*                                */
    short action;               /* A_*                                   */
    int keys[KEYS_PER_BIND];    /* key codes; unused slots are 0         */
    const char *section;        /* help heading                          */
    const char *keyname;        /* keys as shown in the help             */
    const char *help;           /* help text; NULL = not in the help     */
    const char *bar;            /* key in the bottom bar; NULL = absent  */
    const char *hint;           /* its label in the bottom bar           */
    unsigned char prio;         /* bar: lower survives narrower screens  */
} keybind_t;

/* The whole table, in help order. */
const keybind_t *keys_table(size_t *n);

/* Binding of key in ctx, or NULL. */
const keybind_t *keys_lookup(int ctx, int key);

#endif /* MTOP_KEYS_H */
