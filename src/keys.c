/*
 * keys.c - the key map table (see keys.h).
 *
 * Keys planned for later phases would be listed with A_RESERVED so nothing
 * else takes them (pressing one only shows a message); none are left. 'k'
 * is "move up" (vim); the signals menu is F9, as in htop.
 */
#include "keys.h"

#include "term.h"

#define CTRL(c) ((c) & 0x1f)

static const char S_GENERAL[] = "General";
static const char S_LIST[]    = "Process list";
static const char S_SORT[]    = "Sorting";
static const char S_VIEW[]    = "Filtering and view";
static const char S_PROC[]    = "Process actions (all marked ones if any)";
static const char S_TREE[]    = "Tree view";
static const char S_GUARD[]   = "Guard rules";
static const char S_DETAIL[]  = "Process detail";
static const char S_SYSP[]    = "System panels (disk net temp cgroups graph gpu)";
static const char S_FORM[]    = "While typing a rule or a ttl";
static const char S_EDIT[]    = "While typing a filter";
static const char S_MENU[]    = "In menus";
static const char S_HELPW[]   = "In this help";
static const char S_SETUP[]   = "Setup screen (S F2): any tab";
static const char S_SLAYOUT[] = "Setup: Layout tab";
static const char S_SCOLS[]   = "Setup: Columns tab";
static const char S_SCOLORS[] = "Setup: Colors tab";
static const char S_SGEN[]    = "Setup: General tab";
static const char S_SPROF[]   = "Setup: Profiles tab (guard rules never change)";
static const char S_SLIST[]   = "Setup: choosing a panel, metric or size";
static const char S_SCOLOR[]  = "Setup: editing the colours of a role";

static const keybind_t TABLE[] = {
    /* ctx         action        keys                                   section    keyname           help                                               bar      hint      prio */
    { KCTX_LIST, A_HELP,        { '?', KEY_F(1) },                      S_GENERAL, "? F1",           "Show this help",                                   "?",     "help",     1 },
    { KCTX_LIST, A_QUIT,        { 'q', KEY_F(10), CTRL('c') },          S_GENERAL, "q F10 Ctrl-C",   "Quit",                                             "q",     "quit",     1 },
    { KCTX_LIST, A_FOCUS_NEXT,  { '\t' },                               S_GENERAL, "Tab",            "Focus the next panel",                             "Tab",   "focus",    8 },
    { KCTX_LIST, A_FOCUS_PREV,  { KEY_BTAB },                           S_GENERAL, "Shift-Tab",      "Focus the previous panel",                         NULL,    NULL,       0 },
    { KCTX_LIST, A_TIMELINE,    { KEY_F(7) },                           S_GENERAL, "F7",             "Time machine: browse recent samples",               "F7",    "history",  6 },
    { KCTX_LIST, A_HEALTH,      { KEY_F(8) },                           S_GENERAL, "F8",             "System health and anomaly detection",               "F8",    "health",   5 },
    { KCTX_LIST, A_PAUSE,       { 'z' },                                S_GENERAL, "z",              "Pause / resume refreshing",                        "z",     "pause",    7 },
    { KCTX_LIST, A_DELAY_UP,    { '+', '=' },                           S_GENERAL, "+",              "Refresh less often (+0.5 s)",                      "+/-",   "delay",    9 },
    { KCTX_LIST, A_DELAY_DOWN,  { '-', '_' },                           S_GENERAL, "-",              "Refresh more often (-0.5 s)",                      NULL,    NULL,       0 },
    { KCTX_LIST, A_REDRAW,      { CTRL('l') },                          S_GENERAL, "Ctrl-L",         "Refresh now and repaint the screen",               NULL,    NULL,       0 },
    { KCTX_LIST, A_SUSPEND,     { CTRL('z') },                          S_GENERAL, "Ctrl-Z",         "Suspend (type fg in the shell to come back)",      NULL,    NULL,       0 },
    { KCTX_LIST, A_SETUP,       { 'S', KEY_F(2) },                      S_GENERAL, "S F2",           "Setup: layout, columns, colours, options",         "S",     "setup",    6 },
    { KCTX_LIST, A_SAVE,        { 'W' },                                S_GENERAL, "W",              "Save the settings changed here into mtoprc",       NULL,    NULL,       0 },
    { KCTX_LIST, A_PROFILE,     { 'p' },                                S_GENERAL, "p",              "Switch profile: look only, guard rules stay",      "p",     "profile",  12 },
    { KCTX_LIST, A_GROW,        { KEY_ALT_UP, KEY_ALT_DOWN, KEY_ALT_LEFT, KEY_ALT_RIGHT }, S_GENERAL, "Alt+arrows", "Resize the focused panel (Down Right: bigger)", NULL, NULL,      0 },

    { KCTX_LIST, A_PANEL,       { KEY_UP, KEY_DOWN, 'k', 'j' },         S_LIST,    "Up Down k j",    "Move the selection",                               NULL,    NULL,       0 },
    { KCTX_LIST, A_PANEL,       { KEY_PGUP, KEY_PGDN },                 S_LIST,    "PgUp PgDn",      "Move one page",                                    NULL,    NULL,       0 },
    { KCTX_LIST, A_PANEL,       { KEY_HOME, KEY_END, 'g', 'G' },        S_LIST,    "Home End g G",   "First / last process",                             NULL,    NULL,       0 },

    { KCTX_LIST, A_PROC,        { ' ' },                                S_PROC,    "Space",          "Mark / unmark the process and move down",          NULL,    NULL,       0 },
    { KCTX_LIST, A_CLEAR_MARKS, { 'U' },                                S_PROC,    "U",              "Clear every mark",                                 NULL,    NULL,       0 },
    { KCTX_LIST, A_PROC,        { 'x' },                                S_PROC,    "x",              "Send SIGTERM (asks first)",                        "x",     "kill",     6 },
    { KCTX_LIST, A_PROC,        { KEY_F(9) },                           S_PROC,    "F9",             "Choose a signal to send from a menu",              "F9",    "signal",   4 },
    { KCTX_LIST, A_PROC,        { '[', ']' },                           S_PROC,    "[ ]",            "Nice -1 (more priority, needs root) / nice +1",    NULL,    NULL,       0 },
    { KCTX_LIST, A_PROC,        { 'f' },                                S_PROC,    "f",              "Follow the process across re-sorts (f again: stop)", NULL,  NULL,       0 },
    { KCTX_LIST, A_PROC,        { 'w' },                                S_PROC,    "w",              "Watch / unwatch the process (watch panel)",        "w",     "watch",    6 },
    { KCTX_LIST, A_FORGET_DEAD, { KEY_DEL },                            S_PROC,    "Del",            "Forget watched processes that exited",             NULL,    NULL,       0 },
    { KCTX_LIST, A_PROC,        { 'R' },                                S_PROC,    "R",              "New guard rule for the process (one per mark)",    "R",     "rule",     6 },

    { KCTX_LIST, A_DETAIL,      { '\r', '\n' },                         S_DETAIL,  "Enter",          "Detail of the process (also on a watch block)",    "Enter", "detail",   5 },
    { KCTX_LIST, A_DETAIL_ENV,  { 'e' },                                S_DETAIL,  "e",              "Show / hide its environment",                      NULL,    NULL,       0 },
    { KCTX_DETAIL, A_DETAIL_CLOSE, { KEY_ESC, 'q', '\r', '\n' },         S_DETAIL,  "Esc q Enter",    "Close it (with the detail focused q does not quit)", "Esc", "close",    1 },
    { KCTX_DETAIL, A_PANEL,     { KEY_UP, KEY_DOWN, 'k', 'j' },         S_DETAIL,  "Up Down PgUp PgDn", "Scroll it (also g G Home End, wheel)",     "Up/Dn", "scroll",   2 },
    { KCTX_DETAIL, A_PANEL,     { KEY_PGUP, KEY_PGDN, KEY_HOME, KEY_END }, S_DETAIL, NULL,           NULL,                                               NULL,    NULL,       0 },
    { KCTX_DETAIL, A_PANEL,     { 'g', 'G' },                           S_DETAIL,  NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_DETAIL, A_DETAIL_ENV, { 'e' },                               S_DETAIL,  NULL,             NULL,                                               "e",     "environ",  3 },
    { KCTX_DETAIL, A_PROC,      { 'x' },                                S_DETAIL,  "x F9 [ ] w f R", "Act on the process shown, not on the marks",    "x",     "kill",     5 },
    { KCTX_DETAIL, A_PROC,      { KEY_F(9) },                           S_DETAIL,  NULL,             NULL,                                               "F9",    "signal",   4 },
    { KCTX_DETAIL, A_PROC,      { 'w' },                                S_DETAIL,  NULL,             NULL,                                               "w",     "watch",    6 },
    { KCTX_DETAIL, A_PROC,      { 'R' },                                S_DETAIL,  NULL,             NULL,                                               "R",     "rule",     6 },
    { KCTX_DETAIL, A_HELP,      { '?', KEY_F(1) },                      S_DETAIL,  NULL,             NULL,                                               "?",     "help",     1 },
    { KCTX_DETAIL, A_FOCUS_NEXT, { '\t' },                              S_DETAIL,  NULL,             NULL,                                               "Tab",   "focus",    7 },

    { KCTX_LIST, A_NONE,        { 0 },                                  S_SYSP,    "Up Down PgUp PgDn", "Scroll the focused list (also g G Home End, wheel)", NULL, NULL,     0 },
    { KCTX_LIST, A_NONE,        { 0 },                                  S_SYSP,    "[ ] Left Right", "Graph panel: previous / next metric",              NULL,    NULL,       0 },
    { KCTX_LIST, A_NONE,        { 0 },                                  S_SYSP,    "Enter",          "Cgroups panel: list only that cgroup (again: all)", NULL,    NULL,       0 },

    { KCTX_LIST, A_TREE,        { 't' },                                S_TREE,    "t",              "Tree view on / off",                               "t",     "tree",     3 },
    { KCTX_LIST, A_PROC,        { KEY_LEFT, KEY_RIGHT },                S_TREE,    "Left Right",     "Collapse (or go to the parent) / expand",          NULL,    NULL,       0 },
    { KCTX_LIST, A_TREE_EXPAND, { '*' },                                S_TREE,    "*",              "Expand every node",                                NULL,    NULL,       0 },

    { KCTX_LIST, A_GUARD_ADD,   { 'a' },                                S_GUARD,   "a",              "Type a new rule",                                  NULL,    NULL,       0 },
    { KCTX_LIST, A_GUARD_DRY,   { 'd' },                                S_GUARD,   "d",              "Dry run on / off (log only, never act)",           NULL,    NULL,       0 },
    { KCTX_LIST, A_GUARD_DETACH, { 'D' },                               S_GUARD,   "D",              "Leave the rules running in the background (ttl)",  NULL,    NULL,       0 },
    { KCTX_LIST, A_NONE,        { 0 },                                  S_GUARD,   "Space",          "Guard panel: switch the rule on / off",             NULL,    NULL,       0 },
    { KCTX_LIST, A_NONE,        { 0 },                                  S_GUARD,   "Del",            "Guard panel: remove the rule (asks first)",         NULL,    NULL,       0 },
    { KCTX_LIST, A_NONE,        { 0 },                                  S_GUARD,   "g",              "Guard panel: background guards (stop, attach)",     NULL,    NULL,       0 },

    { KCTX_LIST, A_SORT_MENU,   { KEY_F(6) },                           S_SORT,    "F6",             "Choose the sort column from a menu",               "F6",    "sort",     3 },
    { KCTX_LIST, A_SORT_PREV,   { '<', ',' },                           S_SORT,    "<",              "Sort by the previous column",                      NULL,    NULL,       0 },
    { KCTX_LIST, A_SORT_NEXT,   { '>', '.' },                           S_SORT,    ">",              "Sort by the next column",                          NULL,    NULL,       0 },
    { KCTX_LIST, A_SORT_INVERT, { 'I' },                                S_SORT,    "I",              "Invert the sort order",                            NULL,    NULL,       0 },
    { KCTX_LIST, A_SORT_CPU,    { 'P' },                                S_SORT,    "P",              "Sort by CPU",                                      NULL,    NULL,       0 },
    { KCTX_LIST, A_SORT_MEM,    { 'M' },                                S_SORT,    "M",              "Sort by memory",                                   NULL,    NULL,       0 },
    { KCTX_LIST, A_SORT_TIME,   { 'T' },                                S_SORT,    "T",              "Sort by CPU time",                                 NULL,    NULL,       0 },
    { KCTX_LIST, A_SORT_PID,    { 'N' },                                S_SORT,    "N",              "Sort by PID",                                      NULL,    NULL,       0 },

    { KCTX_LIST, A_FILTER,      { '/' },                                S_VIEW,    "/",              "Filter by command (type to narrow the list)",      "/",     "filter",   2 },
    { KCTX_LIST, A_CLEAR,       { KEY_ESC },                            S_VIEW,    "Esc",            "Clear a filter: text, then cgroup, then user",     NULL,    NULL,       0 },
    { KCTX_LIST, A_USER,        { 'u' },                                S_VIEW,    "u",              "Show only one user's processes",                   "u",     "user",     4 },
    { KCTX_LIST, A_CMDLINE,     { 'c' },                                S_VIEW,    "c",              "Command name / full command line",                 "c",     "cmdline",  5 },
    { KCTX_LIST, A_KTHREADS,    { 'K' },                                S_VIEW,    "K",              "Hide / show kernel threads",                       "K",     "kthreads", 10 },
    { KCTX_LIST, A_THREADS,     { 'H' },                                S_VIEW,    "H",              "One row per thread instead of per process",        "H",     "threads",  11 },

    { KCTX_FILTER, A_F_ACCEPT,  { '\r', '\n' },                         S_EDIT,    "Enter",          "Keep the filter and go back to the list",          "Enter", "keep",     1 },
    { KCTX_FILTER, A_F_CANCEL,  { KEY_ESC },                            S_EDIT,    "Esc",            "Clear the filter and go back",                     "Esc",   "clear",    1 },
    { KCTX_FILTER, A_F_BACKSPACE, { 127, CTRL('h') },                   S_EDIT,    "Backspace Del",  "Delete before / under the cursor",                 NULL,    NULL,       0 },
    { KCTX_FILTER, A_F_DELETE,  { KEY_DEL, CTRL('d') },                 S_EDIT,    NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_FILTER, A_F_ERASE,   { CTRL('u') },                          S_EDIT,    "Ctrl-U",         "Erase the whole text",                             "^U",    "erase",    2 },
    { KCTX_FILTER, A_F_ERASE_WORD, { CTRL('w') },                       S_EDIT,    "Ctrl-W",         "Erase the word before the cursor",                 "^W",    "word",     3 },
    { KCTX_FILTER, A_F_LEFT,    { KEY_LEFT, CTRL('b') },                S_EDIT,    "Left Right",     "Move the cursor",                                  NULL,    NULL,       0 },
    { KCTX_FILTER, A_F_RIGHT,   { KEY_RIGHT, CTRL('f') },               S_EDIT,    NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_FILTER, A_F_HOME,    { KEY_HOME, CTRL('a') },                S_EDIT,    "Home End",       "Start / end of the text (Ctrl-A, Ctrl-E)",         NULL,    NULL,       0 },
    { KCTX_FILTER, A_F_END,     { KEY_END, CTRL('e') },                 S_EDIT,    NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_FILTER, A_PANEL,     { KEY_UP, KEY_DOWN, KEY_PGUP, KEY_PGDN }, S_EDIT,  "Up Down PgUp PgDn", "Move in the list while typing",                  NULL,    NULL,       0 },

    { KCTX_FORM, A_E_ACCEPT,    { '\r', '\n' },                         S_FORM,    "Enter",          "Add the rule / detach with that ttl",              "Enter", "ok",       1 },
    { KCTX_FORM, A_E_CANCEL,    { KEY_ESC },                            S_FORM,    "Esc",            "Cancel",                                           "Esc",   "cancel",   1 },
    { KCTX_FORM, A_E_NEXT,      { '\t' },                               S_FORM,    "Tab Shift-Tab",  "Next / previous rule template",                    "Tab",   "template", 2 },
    { KCTX_FORM, A_E_PREV,      { KEY_BTAB },                           S_FORM,    NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_FORM, A_NONE,        { 0 },                                  S_FORM,    "others",         "Edit as in the filter line (Ctrl-U, Ctrl-W...)",   "^U",    "erase",    3 },

    { KCTX_MENU, A_M_UP,        { KEY_UP, 'k' },                        S_MENU,    "Up Down k j",    "Move",                                             "Up/Dn", "move",     2 },
    { KCTX_MENU, A_M_DOWN,      { KEY_DOWN, 'j' },                      S_MENU,    NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_MENU, A_M_PGUP,      { KEY_PGUP },                           S_MENU,    "PgUp PgDn",      "Move one page",                                    NULL,    NULL,       0 },
    { KCTX_MENU, A_M_PGDN,      { KEY_PGDN },                           S_MENU,    NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_MENU, A_M_FIRST,     { KEY_HOME },                           S_MENU,    "Home End",       "First / last item",                                NULL,    NULL,       0 },
    { KCTX_MENU, A_M_LAST,      { KEY_END },                            S_MENU,    NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_MENU, A_M_ACCEPT,    { '\r', '\n', ' ' },                    S_MENU,    "Enter",          "Choose the item",                                  "Enter", "choose",   1 },
    { KCTX_MENU, A_M_CLOSE,     { KEY_ESC, KEY_F(10) },                 S_MENU,    "Esc",            "Close the menu",                                   "Esc",   "close",    1 },
    { KCTX_MENU, A_NONE,        { 0 },                                  S_MENU,    "letters",        "Jump to the first item that starts with them",     "a-z",   "jump",     3 },

    { KCTX_HELP, A_H_UP,        { KEY_UP, 'k' },                        S_HELPW,   NULL,             NULL,                                               "Up/Dn", "scroll",   2 },
    { KCTX_HELP, A_H_DOWN,      { KEY_DOWN, 'j' },                      S_HELPW,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_HELP, A_H_PGUP,      { KEY_PGUP },                           S_HELPW,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_HELP, A_H_PGDN,      { KEY_PGDN, ' ' },                      S_HELPW,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_HELP, A_H_FIRST,     { KEY_HOME, 'g' },                      S_HELPW,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_HELP, A_H_LAST,      { KEY_END, 'G' },                       S_HELPW,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_HELP, A_NONE,        { 0 },                                  S_HELPW,   NULL,             NULL,                                               "Esc",   "close (any key)", 1 },


    { KCTX_SETUP, A_S_CLOSE,    { KEY_ESC, 'q', 'S', KEY_F(2) },        S_SETUP,   "Esc q S F2",     "Close the setup screen (changes stay)",            "Esc",   "close",    1 },
    { KCTX_SETUP, A_SAVE,       { 'W' },                                S_SETUP,   "W",              "Save the settings changed into mtoprc",            "W",     "save",     1 },
    { KCTX_SETUP, A_S_TAB_NEXT, { '\t' },                               S_SETUP,   "Tab Shift-Tab",  "Next / previous tab (also 1 to 5)",                  "Tab",   "tab",      2 },
    { KCTX_SETUP, A_S_TAB_PREV, { KEY_BTAB },                           S_SETUP,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP, A_S_TAB,      { '1', '2', '3', '4' },                     S_SETUP,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP, A_S_TAB,      { '5' },                                    S_SETUP,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP, A_S_UP,       { KEY_UP, 'k' },                        S_SETUP,   "Up Down k j",    "Move in the list (PgUp PgDn Home End too)",        NULL,    NULL,       0 },
    { KCTX_SETUP, A_S_DOWN,     { KEY_DOWN, 'j' },                      S_SETUP,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP, A_S_PGUP,     { KEY_PGUP },                           S_SETUP,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP, A_S_PGDN,     { KEY_PGDN },                           S_SETUP,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP, A_S_FIRST,    { KEY_HOME, 'g' },                      S_SETUP,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP, A_S_LAST,     { KEY_END, 'G' },                       S_SETUP,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP, A_GROW,       { KEY_ALT_UP, KEY_ALT_DOWN, KEY_ALT_LEFT, KEY_ALT_RIGHT }, S_SETUP, "Alt+arrows", "Resize the selected panel",            NULL,    NULL,       0 },

    { KCTX_SETUP_LAYOUT, A_S_SPLIT_H, { 'h' },                          S_SLAYOUT, "h v",            "Split the panel: new panel right / below",         "h/v",   "split",    1 },
    { KCTX_SETUP_LAYOUT, A_S_SPLIT_V, { 'v' },                          S_SLAYOUT, NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_LAYOUT, A_S_KIND,  { 'c' },                            S_SLAYOUT, "c",              "Change the kind of the panel",                     "c",     "kind",     2 },
    { KCTX_SETUP_LAYOUT, A_S_REMOVE, { KEY_DEL, 'x' },                  S_SLAYOUT, "Del x",          "Remove the panel or split (the other side grows)", "Del",   "remove",   2 },
    { KCTX_SETUP_LAYOUT, A_S_BIGGER, { '+', '=' },                      S_SLAYOUT, "+ -",            "Split size: first side bigger / smaller",          "+/-",   "size",     3 },
    { KCTX_SETUP_LAYOUT, A_S_SMALLER, { '-', '_' },                     S_SLAYOUT, NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_LAYOUT, A_S_SIZE,  { 'e' },                            S_SLAYOUT, "e",              "Type the split size (40%, 12 rows/cols or auto)",  NULL,    NULL,       0 },
    { KCTX_SETUP_LAYOUT, A_S_SWAP,  { 's' },                            S_SLAYOUT, "s",              "Swap the two sides of the split",                  "s",     "swap",     4 },
    { KCTX_SETUP_LAYOUT, A_S_PRESET, { 'p' },                           S_SLAYOUT, "p",              "Load a preset (default server laptop)",            "p",     "preset",   4 },
    { KCTX_SETUP_LAYOUT, A_S_ENTER, { '\r', '\n' },                     S_SLAYOUT, "Enter",          "Panel: change its kind; split: type its size",     NULL,    NULL,       0 },

    { KCTX_SETUP_COLUMNS, A_S_TOGGLE, { ' ', '\r', '\n' },              S_SCOLS,   "Space Enter",    "Show / hide the column",                           "Space", "on/off",   1 },
    { KCTX_SETUP_COLUMNS, A_S_MOVE_UP, { '[', '-' },                    S_SCOLS,   "[ ]",            "Move the column left / right (also - +)",          "[ ]",   "move",     2 },
    { KCTX_SETUP_COLUMNS, A_S_MOVE_DOWN, { ']', '+' },                  S_SCOLS,   NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_COLUMNS, A_S_SORT, { 's' },                            S_SCOLS,   "s",              "Sort by the column (again: invert)",               "s",     "sort",     3 },

    { KCTX_SETUP_COLORS, A_S_TOGGLE, { ' ', '\r', '\n' },               S_SCOLORS, "Enter Space",    "On a theme: use it; on a role: edit its colours",  "Enter", "use/edit", 1 },
    { KCTX_SETUP_COLORS, A_S_REMOVE, { KEY_DEL, 'x' },                  S_SCOLORS, "Del x",          "Role back to the theme's colours",                 "x",     "theme",    2 },

    { KCTX_SETUP_GENERAL, A_S_TOGGLE, { ' ', '\r', '\n' },              S_SGEN,    "Space Enter",    "Switch the option on / off",                       "Space", "toggle",   1 },
    { KCTX_SETUP_GENERAL, A_S_MORE, { '+', '=', KEY_RIGHT },            S_SGEN,    "+ - Left Right", "Refresh delay +0.5 s / -0.5 s",                    "+/-",   "delay",    2 },
    { KCTX_SETUP_GENERAL, A_S_LESS, { '-', '_', KEY_LEFT },             S_SGEN,    NULL,             NULL,                                               NULL,    NULL,       0 },

    { KCTX_SETUP_PROFILES, A_S_TOGGLE, { '\r', '\n', ' ' },            S_SPROF,   "Enter Space",    "Switch to the profile ((none): mtoprc alone)",     "Enter", "switch",   1 },
    { KCTX_SETUP_PROFILES, A_S_P_NEW, { 'n' },                          S_SPROF,   "n",              "Save the current settings as a new profile",       "n",     "new",      2 },
    { KCTX_SETUP_PROFILES, A_S_P_SAVE, { 'o' },                         S_SPROF,   "o",              "Overwrite the profile with the current settings",  "o",     "overwrite", 3 },
    { KCTX_SETUP_PROFILES, A_S_REMOVE, { KEY_DEL, 'x' },                S_SPROF,   "Del x",          "Delete the profile (asks first)",                  "Del",   "delete",   3 },

    { KCTX_SETUP_LIST, A_S_ACCEPT, { '\r', '\n', ' ' },                  S_SLIST,   "Enter",          "Use it",                                           "Enter", "ok",       1 },
    { KCTX_SETUP_LIST, A_S_CANCEL, { KEY_ESC },                         S_SLIST,   "Esc",            "Back without changing anything",                   "Esc",   "back",     1 },
    { KCTX_SETUP_LIST, A_NONE,      { 0 },                              S_SLIST,   "Up Down letters", "Move; letters jump to a name",                    "Up/Dn", "move",     2 },

    { KCTX_SETUP_COLOR, A_C_ACCEPT, { '\r', '\n' },                      S_SCOLOR,  "Enter",          "Keep the colours (W saves them)",                  "Enter", "ok",       1 },
    { KCTX_SETUP_COLOR, A_C_CANCEL, { KEY_ESC },                        S_SCOLOR,  "Esc",            "Cancel: the role gets back what it had",           "Esc",   "cancel",   1 },
    { KCTX_SETUP_COLOR, A_C_UP,     { KEY_UP, 'k' },                    S_SCOLOR,  "Up Down Tab",    "Move between the fields (Tab: next block)",        NULL,    NULL,       0 },
    { KCTX_SETUP_COLOR, A_C_DOWN,   { KEY_DOWN, 'j' },                  S_SCOLOR,  NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_COLOR, A_C_SECTION, { '\t', KEY_BTAB },                S_SCOLOR,  NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_COLOR, A_C_LESS,   { KEY_LEFT, 'h', ',' },             S_SCOLOR,  "Left Right",     "Channel -1 / +1; move in the attributes and palette", "<- ->", "1",     2 },
    { KCTX_SETUP_COLOR, A_C_MORE,   { KEY_RIGHT, 'l', '.' },            S_SCOLOR,  NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_COLOR, A_C_LESS16, { '[', '-', KEY_ALT_LEFT, KEY_PGDN }, S_SCOLOR, "[ ] - + PgDn PgUp", "Channel -16 / +16",                          "[ ]",   "16",       3 },
    { KCTX_SETUP_COLOR, A_C_MORE16, { ']', '+', KEY_ALT_RIGHT, KEY_PGUP }, S_SCOLOR, NULL,            NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_COLOR, A_C_HEX,    { '#' },                            S_SCOLOR,  "#",              "Type the colour as #rrggbb (or #rgb)",             "#",     "hex",      3 },
    { KCTX_SETUP_COLOR, A_C_TOGGLE, { ' ' },                            S_SCOLOR,  "Space",          "Colour: default / RGB; attribute on / off; pick from the palette", "Space", "toggle", 4 },
    { KCTX_SETUP_COLOR, A_C_BOLD,   { 'b' },                            S_SCOLOR,  "b d r",          "Bold / dim / reverse on or off",                   "b d r", "attr",     5 },
    { KCTX_SETUP_COLOR, A_C_DIM,    { 'd' },                            S_SCOLOR,  NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_COLOR, A_C_REVERSE, { 'r' },                           S_SCOLOR,  NULL,             NULL,                                               NULL,    NULL,       0 },
    { KCTX_SETUP_COLOR, A_C_RESET,  { 'x', KEY_DEL },                   S_SCOLOR,  "x Del",          "Back to the theme's colours (Esc still restores)", "x",     "theme",    4 },
};

const keybind_t *keys_table(size_t *n)
{
    *n = sizeof TABLE / sizeof TABLE[0];
    return TABLE;
}

const keybind_t *keys_lookup(int ctx, int key)
{
    size_t i;
    int k;

    if (key == 0)
        return NULL;
    for (i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++) {
        if (TABLE[i].ctx != ctx || TABLE[i].action == A_NONE)
            continue;
        for (k = 0; k < KEYS_PER_BIND; k++)
            if (TABLE[i].keys[k] == key)
                return &TABLE[i];
    }
    return NULL;
}
