/*
 * test_profile.c - unit tests for saved profiles: names, listing, the
 * layered load, saving and deleting. No framework: every check prints
 * ok/FAIL and the exit status is non-zero on failure. It only touches a
 * temporary XDG_CONFIG_HOME/HOME.
 */
#define _GNU_SOURCE

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"
#include "profile.h"

static int g_checks;
static int g_failures;

static void check(int cond, const char *name)
{
    g_checks++;
    if (cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        g_failures++;
    }
}

static void check_str(const char *got, const char *want, const char *name)
{
    g_checks++;
    if (got && strcmp(got, want) == 0) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s: got '%s', want '%s'\n",
               name, got ? got : "(null)", want);
        g_failures++;
    }
}

static void join(char *out, size_t cap, const char *dir, const char *name)
{
    snprintf(out, cap, "%s/%s", dir, name);
}

static int write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");

    if (!f)
        return -1;
    fputs(text, f);
    return fclose(f) == 0 ? 0 : -1;
}

static int read_file(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "r");
    size_t n;

    if (!f)
        return -1;
    n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    return fclose(f) == 0 ? (int)n : -1;
}

static void rm_rf(const char *path)
{
    struct stat st;

    if (lstat(path, &st) != 0)
        return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        struct dirent *de;

        if (d) {
            while ((de = readdir(d)) != NULL) {
                char child[1024];

                if (strcmp(de->d_name, ".") == 0 ||
                    strcmp(de->d_name, "..") == 0)
                    continue;
                join(child, sizeof child, path, de->d_name);
                rm_rf(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static void make_dir(const char *path)
{
    if (mkdir(path, 0700) != 0)
        printf("FAIL cannot create %s\n", path);
}

int main(void)
{
    char root[] = "/tmp/mtop-profile-XXXXXX";
    char xdg[512], home[512], dir[512], path[512], err[512];
    char names[PROFILE_LIST_MAX][PROFILE_NAME_MAX];
    config_t c;
    int n;

    if (!mkdtemp(root)) {
        perror("mkdtemp");
        return 1;
    }
    join(xdg, sizeof xdg, root, "xdg");
    join(home, sizeof home, root, "home");
    make_dir(xdg);
    make_dir(home);
    setenv("XDG_CONFIG_HOME", xdg, 1);
    setenv("HOME", home, 1);

    /* ---- names -------------------------------------------------------- */
    check(profile_name_ok("server"), "name server is valid");
    check(profile_name_ok("a"), "one-character name is valid");
    check(profile_name_ok("debug-leak_1.2"), "dots, dashes and underscores");
    {
        char n32[PROFILE_NAME_MAX], n33[PROFILE_NAME_MAX + 1];

        memset(n32, 'a', PROFILE_NAME_MAX - 1);
        n32[PROFILE_NAME_MAX - 1] = '\0';
        check(profile_name_ok(n32), "32-character name is valid");
        memset(n33, 'a', PROFILE_NAME_MAX);
        n33[PROFILE_NAME_MAX] = '\0';
        check(!profile_name_ok(n33), "33-character name is invalid");
    }
    check(!profile_name_ok(NULL), "NULL name is invalid");
    check(!profile_name_ok(""), "empty name is invalid");
    check(!profile_name_ok(".hidden"), "leading dot is invalid");
    check(!profile_name_ok(".."), "dot-dot is invalid");
    check(!profile_name_ok("a/b"), "slash is invalid");
    check(!profile_name_ok("a b"), "space is invalid");
    check(!profile_name_ok("a@b"), "at sign is invalid");
    check(!profile_name_ok("é"), "non-ASCII is invalid");

    /* ---- directory and file paths ------------------------------------- */
    join(dir, sizeof dir, xdg, "mtop/profiles");
    check(profile_dir(path, sizeof path, err, sizeof err) != NULL &&
          strcmp(path, dir) == 0, "profile_dir uses XDG_CONFIG_HOME");
    check(profile_path("server", path, sizeof path, err, sizeof err) != NULL &&
          strstr(path, "/mtop/profiles/server.rc") != NULL,
          "profile_path appends name and .rc");
    check(profile_path("bad name", path, sizeof path, err, sizeof err) == NULL,
          "profile_path rejects a bad name");

    unsetenv("XDG_CONFIG_HOME");
    join(path, sizeof path, home, ".config/mtop/profiles");
    check(profile_dir(dir, sizeof dir, err, sizeof err) != NULL &&
          strcmp(dir, path) == 0, "profile_dir falls back to HOME");
    setenv("XDG_CONFIG_HOME", xdg, 1);

    unsetenv("XDG_CONFIG_HOME");
    unsetenv("HOME");
    check(profile_dir(dir, sizeof dir, err, sizeof err) == NULL &&
          strstr(err, "XDG_CONFIG_HOME") != NULL,
          "profile_dir reports a missing location");
    setenv("XDG_CONFIG_HOME", xdg, 1);
    setenv("HOME", home, 1);

    /* ---- listing ------------------------------------------------------ */
    join(path, sizeof path, xdg, "mtop");
    make_dir(path);
    join(dir, sizeof dir, xdg, "mtop/profiles");
    make_dir(dir);
    join(path, sizeof path, dir, "b.rc");
    check(write_file(path, "delay = 2\n") == 0, "write b.rc");
    join(path, sizeof path, dir, "a.rc");
    check(write_file(path, "delay = 1\n") == 0, "write a.rc");
    join(path, sizeof path, dir, "c.rc");
    check(write_file(path, "delay = 3\n") == 0, "write c.rc");
    join(path, sizeof path, dir, "bad name.rc");
    check(write_file(path, "delay = 4\n") == 0, "write bad name.rc");
    join(path, sizeof path, dir, ".hidden.rc");
    check(write_file(path, "delay = 5\n") == 0, "write .hidden.rc");
    join(path, sizeof path, dir, "notes.txt");
    check(write_file(path, "not a profile\n") == 0, "write notes.txt");
    join(path, sizeof path, dir, "directory.rc");
    make_dir(path);
    {
        char target[512], link[512];
        char longname[PROFILE_NAME_MAX + 16];

        join(target, sizeof target, dir, "a.rc");
        join(link, sizeof link, dir, "link.rc");
        check(symlink(target, link) == 0, "make link.rc symlink");
        memset(longname, 'x', PROFILE_NAME_MAX);
        longname[PROFILE_NAME_MAX] = '\0';
        strcat(longname, ".rc");
        join(path, sizeof path, dir, longname);
        check(write_file(path, "delay = 6\n") == 0, "write overlong name");
    }

    n = profile_list(names, PROFILE_LIST_MAX);
    check(n == 3, "profile_list returns only the three good profiles");
    if (n == 3) {
        check_str(names[0], "a", "profiles are sorted (a)");
        check_str(names[1], "b", "profiles are sorted (b)");
        check_str(names[2], "c", "profiles are sorted (c)");
    }
    check(profile_list(names, 2) == 2, "profile_list honours max");
    check(profile_list(NULL, 3) == 0, "profile_list rejects a NULL array");

    {
        char empty_root[512];

        join(empty_root, sizeof empty_root, root, "empty");
        make_dir(empty_root);
        setenv("XDG_CONFIG_HOME", empty_root, 1);
        check(profile_list(names, PROFILE_LIST_MAX) == 0,
              "a missing profiles directory lists nothing");
        setenv("XDG_CONFIG_HOME", xdg, 1);
    }

    /* ---- layered load ------------------------------------------------- */
    join(path, sizeof path, xdg, "mtop/mtoprc");
    check(write_file(path,
        "# main configuration\n"
        "profile = work\n"
        "columns = pid\n"
        "theme = light\n"
        "delay = 5\n") == 0, "write mtoprc");
    join(path, sizeof path, dir, "work.rc");
    check(write_file(path,
        "# only the differences\n"
        "delay = 1.5\n"
        "sort = -pid\n") == 0, "write work.rc");

    check(profile_load(&c, NULL, NULL, err, sizeof err) == 0,
          "load without a profile");
    check(c.delay == 5.0, "mtoprc delay applies without a profile");
    check_str(c.profile, "work", "mtoprc profile key is reported");

    check(profile_load(&c, NULL, "work", err, sizeof err) == 0,
          "load the work profile");
    check(c.delay == 1.5, "profile overrides mtoprc delay");
    check(c.sort_desc == 1, "profile sort order applies");
    check_str(c.sort, "pid", "profile sort column applies");
    check_str(c.columns, "pid", "columns only in mtoprc are kept");
    check_str(c.theme, "light", "theme only in mtoprc is kept");

    check(profile_load(&c, NULL, "missing", err, sizeof err) != 0,
          "a missing profile is an error");
    check(strstr(err, "profile 'missing' not found in ") != NULL,
          "missing profile error names the profile and directory");

    join(path, sizeof path, dir, "chain.rc");
    check(write_file(path, "profile = other\n") == 0, "write chain.rc");
    check(profile_load(&c, NULL, "chain", err, sizeof err) != 0,
          "a profile key inside a profile is an error");
    check(strstr(err, "'profile' is not allowed inside a profile") != NULL,
          "the chain error explains the rule");

    check(profile_load(&c, NULL, "bad name", err, sizeof err) != 0,
          "load rejects a bad profile name");

    /* ---- save --------------------------------------------------------- */
    join(path, sizeof path, dir, "keep.rc");
    check(write_file(path, "# keep this comment\ndelay = 2\n") == 0,
          "write keep.rc");
    {
        static const char *const keys[] = { "columns", "sort" };
        static const char *const values[] = { "pid command", "pid" };
        char out[1024];

        check(profile_save("keep", keys, values, 2, err, sizeof err) == 0,
              "save into an existing profile");
        check(read_file(path, out, sizeof out) >= 0, "read saved profile");
        check_str(out,
            "# keep this comment\ndelay = 2\n"
            "columns = pid command\nsort = pid\n",
            "save keeps comments and other keys");
    }

    join(path, sizeof path, dir, "new.rc");
    unlink(path);
    {
        static const char *const keys[] = { "delay" };
        static const char *const values[] = { "1.5" };
        struct stat st;

        check(profile_save("new", keys, values, 1, err, sizeof err) == 0,
              "create a new profile");
        check(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600,
              "a new profile file is 0600");
    }

    {
        char fresh[512], fresh_profiles[512], fresh_file[512];
        static const char *const keys[] = { "delay" };
        static const char *const values[] = { "2" };
        struct stat st;

        join(fresh, sizeof fresh, root, "fresh");
        make_dir(fresh);
        setenv("XDG_CONFIG_HOME", fresh, 1);
        check(profile_save("first", keys, values, 1, err, sizeof err) == 0,
              "save creates missing directories");
        join(fresh_profiles, sizeof fresh_profiles, fresh, "mtop/profiles");
        join(fresh_file, sizeof fresh_file, fresh_profiles, "first.rc");
        check(stat(fresh_profiles, &st) == 0 &&
              (st.st_mode & 0777) == 0700,
              "created profiles directory is 0700");
        check(stat(fresh_file, &st) == 0 && (st.st_mode & 0777) == 0600,
              "created profile in a new directory is 0600");
        setenv("XDG_CONFIG_HOME", xdg, 1);
    }

    /* ---- delete ------------------------------------------------------- */
    join(path, sizeof path, dir, "keep.rc");
    check(profile_delete("keep", err, sizeof err) == 0, "delete a profile");
    check(access(path, F_OK) != 0, "the deleted profile is gone");
    check(profile_delete("keep", err, sizeof err) != 0,
          "deleting a missing profile is an error");
    check(strstr(err, "profile 'keep' not found in ") != NULL,
          "missing delete error names the profile and directory");
    check(profile_delete("bad name", err, sizeof err) != 0,
          "delete rejects a bad profile name");

    /* ---- active profile ---------------------------------------------- */
    check_str(profile_active(), "", "no active profile by default");
    profile_set_active("work");
    check_str(profile_active(), "work", "profile_set_active stores a name");
    profile_set_active("");
    check_str(profile_active(), "", "an empty name clears the profile");
    profile_set_active("bad name");
    check_str(profile_active(), "", "an invalid name clears the profile");

    rm_rf(root);
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
