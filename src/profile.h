/*
 * profile.h - 1.1: saved profiles, named configurations to switch between
 * (e.g. "server", "laptop", "debug-leak").
 *
 * A profile is a file in the profiles directory,
 * $XDG_CONFIG_HOME/mtop/profiles/<name>.rc (else
 * $HOME/.config/mtop/profiles/<name>.rc), with the same "key = value"
 * lines as mtoprc. It is an overlay: the effective configuration is
 *
 *   built-in defaults -> mtoprc -> profile -> command line
 *
 * so a profile only needs the keys it changes. mtoprc may say
 * "profile = NAME" to start with one; --profile NAME (or --profile "" for
 * none) overrides that. A "profile" key inside a profile file is an error
 * (no chains). Rules ("rule = ...") in a profile are added at startup
 * like mtoprc rules; switching profiles at run time never adds or
 * removes guard rules (the UI says so), it changes the look: layout,
 * columns, sort, theme, colours, delay, tree/threads, filters.
 *
 * Names: 1..PROFILE_NAME_MAX-1 bytes of [A-Za-z0-9._-], not starting
 * with '.', so a name is always a plain file name.
 */
#ifndef MTOP_PROFILE_H
#define MTOP_PROFILE_H

#include <stddef.h>

#include "config.h"

#define PROFILE_NAME_MAX 33     /* 32 bytes + NUL */
#define PROFILE_LIST_MAX 64

/* 1 if name is valid (see above). */
int profile_name_ok(const char *name);

/* Profiles directory (not created). buf gets the path; NULL with a
 * message when no location can be made (no HOME). */
const char *profile_dir(char *buf, size_t cap, char *err, size_t errcap);

/* Path of a profile file; NULL with a message for a bad name. */
const char *profile_path(const char *name, char *buf, size_t cap,
                         char *err, size_t errcap);

/* Names of the existing profiles, sorted (strcmp), at most max. Returns
 * how many; a missing directory is 0. Files with bad names are skipped. */
int profile_list(char names[][PROFILE_NAME_MAX], int max);

/*
 * The effective configuration for a profile: c = defaults, then the main
 * config file main_path (NULL = default location; missing is fine), then
 * the profile file (must exist; name NULL or "" = no profile, and then a
 * "profile =" key in mtoprc is NOT followed either). The "profile" key of
 * mtoprc is reported in c->profile; this function does not follow it by
 * itself (main does: load once, read c->profile, call again with it).
 * Returns 0, or -1 with "file:line: ..." in err.
 */
int profile_load(config_t *c, const char *main_path, const char *name,
                 char *err, size_t errcap);

/*
 * Write keys/values into the profile file (created 0600 with its
 * directory 0700 when missing), with config_write_keys() semantics: other
 * lines are kept. The UI passes the same keys it saves to mtoprc.
 */
int profile_save(const char *name, const char *const keys[],
                 const char *const values[], int n, char *err, size_t errcap);

/* Delete a profile file. 0, or -1 with a message. */
int profile_delete(const char *name, char *err, size_t errcap);

/*
 * Name of the profile active for this run, for the UI; "" when none. The
 * pointer stays valid for the life of the process. profile_set_active()
 * copies the name; an invalid name (or NULL) means no profile.
 */
const char *profile_active(void);
void profile_set_active(const char *name);

#endif /* MTOP_PROFILE_H */
