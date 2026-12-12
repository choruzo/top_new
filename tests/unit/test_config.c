/*
 * test_config.c - unit tests for the mtoprc parser. No framework: every
 * check prints ok/FAIL and the exit status is non-zero on failure.
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"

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

static void join(char *out, size_t cap, const char *dir, const char *name)
{
    snprintf(out, cap, "%s/%s", dir, name);
}

int main(void)
{
    char dir[] = "/tmp/mtop-config-XXXXXX";
    char path[512], err[512];
    config_t c;

    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }

    /* Defaults. */
    config_defaults(&c);
    check(c.delay == 2.0, "default delay is 2.0");
    check(c.sort_desc == CONFIG_AUTO, "default sort order is auto");
    check(c.colors == CONFIG_COLOR_AUTO, "default colors is auto");
    check(c.ascii == CONFIG_AUTO, "default ascii is auto");
    check(c.mouse == CONFIG_AUTO, "default mouse is auto");
    check(c.cmdline == CONFIG_OFF, "default cmdline is off");
    check(c.hide_kthreads == CONFIG_OFF, "default hide_kthreads is off");
    check(c.user[0] == '\0', "default user is empty (everyone)");
    check(c.layout[0] == '\0' && c.columns[0] == '\0' &&
          c.sort[0] == '\0' && c.theme[0] == '\0',
          "default strings are empty");

    /* config_set: valid values. */
    check(config_set(&c, "layout", "vsplit(40%, cpu)", err, sizeof err) == 0,
          "set layout");
    check_str(c.layout, "vsplit(40%, cpu)", "layout stored");
    check(config_set(&c, "columns", "pid user cpu", err, sizeof err) == 0,
          "set columns");
    check_str(c.columns, "pid user cpu", "columns stored");

    check(config_set(&c, "sort", "-cpu", err, sizeof err) == 0, "set sort -cpu");
    check_str(c.sort, "cpu", "sort prefix removed");
    check(c.sort_desc == 1, "sort -cpu means descending");

    check(config_set(&c, "sort", "+pid", err, sizeof err) == 0, "set sort +pid");
    check(c.sort_desc == 0, "sort +pid means ascending");

    check(config_set(&c, "sort", "mem", err, sizeof err) == 0, "set sort mem");
    check(c.sort_desc == CONFIG_AUTO, "sort without prefix is auto");

    check(config_set(&c, "delay", "0.1", err, sizeof err) == 0, "delay 0.1");
    check(config_set(&c, "delay", "3600", err, sizeof err) == 0, "delay 3600");
    check(config_set(&c, "delay", "2.5", err, sizeof err) == 0, "delay 2.5");
    check(c.delay == 2.5, "delay stored");

    check(config_set(&c, "colors", "auto", err, sizeof err) == 0, "colors auto");
    check(config_set(&c, "colors", "none", err, sizeof err) == 0, "colors none");
    check(c.colors == CONFIG_COLOR_NONE, "colors none stored");
    check(config_set(&c, "colors", "8", err, sizeof err) == 0, "colors 8");
    check(config_set(&c, "colors", "16", err, sizeof err) == 0, "colors 16");
    check(config_set(&c, "colors", "256", err, sizeof err) == 0, "colors 256");
    check(config_set(&c, "colors", "true", err, sizeof err) == 0, "colors true");
    check(c.colors == CONFIG_COLOR_TRUE, "colors true stored");

    check(config_set(&c, "ascii", "on", err, sizeof err) == 0, "ascii on");
    check(c.ascii == CONFIG_ON, "ascii on stored");
    check(config_set(&c, "ascii", "off", err, sizeof err) == 0, "ascii off");
    check(c.ascii == CONFIG_OFF, "ascii off stored");
    check(config_set(&c, "ascii", "yes", err, sizeof err) == 0, "ascii yes");
    check(c.ascii == CONFIG_ON, "ascii yes means on");
    check(config_set(&c, "ascii", "no", err, sizeof err) == 0, "ascii no");
    check(c.ascii == CONFIG_OFF, "ascii no means off");
    check(config_set(&c, "ascii", "auto", err, sizeof err) == 0, "ascii auto");

    check(config_set(&c, "mouse", "false", err, sizeof err) == 0, "mouse false");
    check(c.mouse == CONFIG_OFF, "mouse false stored");
    check(config_set(&c, "mouse", "true", err, sizeof err) == 0, "mouse true");
    check(c.mouse == CONFIG_ON, "mouse true stored");

    check(config_set(&c, "theme", "dark", err, sizeof err) == 0, "set theme");
    check_str(c.theme, "dark", "theme stored");

    check(config_set(&c, "cmdline", "on", err, sizeof err) == 0,
          "cmdline on");
    check(c.cmdline == CONFIG_ON, "cmdline on stored");
    check(config_set(&c, "cmdline", "off", err, sizeof err) == 0,
          "cmdline off");
    check(c.cmdline == CONFIG_OFF, "cmdline off stored");
    check(config_set(&c, "cmdline", "yes", err, sizeof err) == 0,
          "cmdline yes");
    check(c.cmdline == CONFIG_ON, "cmdline yes means on");

    check(config_set(&c, "hide_kthreads", "true", err, sizeof err) == 0,
          "hide_kthreads true");
    check(c.hide_kthreads == CONFIG_ON, "hide_kthreads true stored");
    check(config_set(&c, "hide_kthreads", "no", err, sizeof err) == 0,
          "hide_kthreads no");
    check(c.hide_kthreads == CONFIG_OFF, "hide_kthreads no means off");

    check(config_set(&c, "user", "54321", err, sizeof err) == 0,
          "set user uid");
    check_str(c.user, "54321", "user uid stored");
    check(config_set(&c, "user", "alice", err, sizeof err) == 0,
          "set user name");
    check_str(c.user, "alice", "user name stored");
    check(config_set(&c, "user", "", err, sizeof err) == 0,
          "set empty user (everyone)");
    check_str(c.user, "", "empty user stored");

    /* config_set: invalid values. */
    check(config_set(&c, "delay", "0", err, sizeof err) != 0,
          "delay 0 rejected");
    check(config_set(&c, "delay", "3601", err, sizeof err) != 0,
          "delay 3601 rejected");
    check(config_set(&c, "delay", "abc", err, sizeof err) != 0,
          "delay abc rejected");
    check(config_set(&c, "delay", "1x", err, sizeof err) != 0,
          "delay trailing garbage rejected");
    check(config_set(&c, "delay", "nan", err, sizeof err) != 0,
          "delay nan rejected");
    check(config_set(&c, "colors", "64", err, sizeof err) != 0,
          "colors 64 rejected");
    check(config_set(&c, "ascii", "maybe", err, sizeof err) != 0,
          "ascii maybe rejected");
    check(config_set(&c, "cmdline", "auto", err, sizeof err) != 0,
          "cmdline auto rejected (not a switch)");
    check(config_set(&c, "hide_kthreads", "maybe", err, sizeof err) != 0,
          "hide_kthreads maybe rejected");
    check(config_set(&c, "laout", "x", err, sizeof err) != 0,
          "unknown key rejected");
    check(strstr(err, "layout") != NULL, "unknown key suggests layout");

    {
        char big[600];

        memset(big, 'a', sizeof big - 1);
        big[sizeof big - 1] = '\0';
        check(config_set(&c, "layout", big, err, sizeof err) != 0,
              "overlong layout rejected");
    }

    {
        char name63[64], name64[65];

        memset(name63, 'u', 63);
        name63[63] = '\0';
        check(config_set(&c, "user", name63, err, sizeof err) == 0,
              "63-character user accepted");
        memset(name64, 'u', 64);
        name64[64] = '\0';
        check(config_set(&c, "user", name64, err, sizeof err) != 0,
              "64-character user rejected");
    }

    {
        char long_key[200];

        memset(long_key, 'x', sizeof long_key - 1);
        long_key[sizeof long_key - 1] = '\0';
        check(config_set(&c, long_key, "1", err, sizeof err) != 0,
              "very long unknown key rejected");
    }

    /* Default file: missing is not an error. */
    setenv("XDG_CONFIG_HOME", dir, 1);
    config_defaults(&c);
    check(config_load(&c, NULL, err, sizeof err) == 0,
          "missing default mtoprc is ok");
    check(c.delay == 2.0, "missing default keeps defaults");

    /* Explicit file: missing is an error. */
    join(path, sizeof path, dir, "missing.rc");
    check(config_load(&c, path, err, sizeof err) != 0,
          "missing explicit mtoprc is an error");
    check(strstr(err, "missing.rc") != NULL, "error names the file");

    /* A full valid file, with comments, spacing and quotes. */
    join(path, sizeof path, dir, "valid.rc");
    check(write_file(path,
        "# a comment\n"
        "\n"
        "  layout = \"vsplit(40%, cpu)\"  \n"
        "columns = pid user cpu\n"
        "sort = -cpu\n"
        "delay = 1.5\n"
        "colors = 256\n"
        "ascii = on\n"
        "mouse = off\n"
        "theme = dark\n"
        "cmdline = on\n"
        "hide_kthreads = yes\n"
        "user = alice\n") == 0, "write valid.rc");
    config_defaults(&c);
    check(config_load(&c, path, err, sizeof err) == 0, "load valid.rc");
    check_str(c.layout, "vsplit(40%, cpu)", "file layout parsed");
    check_str(c.columns, "pid user cpu", "file columns parsed");
    check_str(c.sort, "cpu", "file sort parsed");
    check(c.sort_desc == 1, "file sort order parsed");
    check(c.delay == 1.5, "file delay parsed");
    check(c.colors == CONFIG_COLOR_256, "file colors parsed");
    check(c.ascii == CONFIG_ON, "file ascii parsed");
    check(c.mouse == CONFIG_OFF, "file mouse parsed");
    check_str(c.theme, "dark", "file theme parsed");
    check(c.cmdline == CONFIG_ON, "file cmdline parsed");
    check(c.hide_kthreads == CONFIG_ON, "file hide_kthreads parsed");
    check_str(c.user, "alice", "file user parsed");

    /* Errors carry "file:line:". */
    join(path, sizeof path, dir, "badkey.rc");
    check(write_file(path, "# ok\nlaout = x\n") == 0, "write badkey.rc");
    config_defaults(&c);
    check(config_load(&c, path, err, sizeof err) != 0, "bad key fails");
    check(strstr(err, "badkey.rc:2:") != NULL, "bad key reports file:line");

    join(path, sizeof path, dir, "badvalue.rc");
    check(write_file(path, "delay = 0\n") == 0, "write badvalue.rc");
    check(config_load(&c, path, err, sizeof err) != 0, "bad value fails");
    check(strstr(err, "badvalue.rc:1:") != NULL, "bad value reports file:line");

    join(path, sizeof path, dir, "badline.rc");
    check(write_file(path, "layout\n") == 0, "write badline.rc");
    check(config_load(&c, path, err, sizeof err) != 0, "line without = fails");
    check(strstr(err, "expected key = value") != NULL,
          "line without = explains the format");

    join(path, sizeof path, dir, "quote.rc");
    check(write_file(path, "layout = \"abc\n") == 0, "write quote.rc");
    check(config_load(&c, path, err, sizeof err) != 0,
          "unterminated quote fails");
    check(strstr(err, "unterminated") != NULL, "quote error is explicit");

    /* Default location under XDG_CONFIG_HOME. */
    join(path, sizeof path, dir, "mtop");
    check(mkdir(path, 0700) == 0, "create XDG mtop directory");
    join(path, sizeof path, dir, "mtop/mtoprc");
    check(write_file(path, "delay = 3.5\n") == 0, "write default mtoprc");
    config_defaults(&c);
    check(config_load(&c, NULL, err, sizeof err) == 0, "load default mtoprc");
    check(c.delay == 3.5, "default mtoprc applied");

    /* HOME fallback when XDG_CONFIG_HOME is unset. */
    unsetenv("XDG_CONFIG_HOME");
    join(path, sizeof path, dir, "home");
    check(mkdir(path, 0700) == 0, "create fake HOME");
    setenv("HOME", path, 1);
    join(path, sizeof path, dir, "home/.config");
    check(mkdir(path, 0700) == 0, "create HOME .config");
    join(path, sizeof path, dir, "home/.config/mtop");
    check(mkdir(path, 0700) == 0, "create HOME mtop");
    join(path, sizeof path, dir, "home/.config/mtop/mtoprc");
    check(write_file(path, "delay = 4.5\n") == 0, "write HOME mtoprc");
    config_defaults(&c);
    check(config_load(&c, NULL, err, sizeof err) == 0, "load HOME mtoprc");
    check(c.delay == 4.5, "HOME mtoprc applied");

    /* ---- phase 7: config_path and config_write_keys ------------------- */

    {
        char out[4096];
        struct stat st;

        setenv("XDG_CONFIG_HOME", dir, 1);
        join(path, sizeof path, dir, "explicit.rc");
        check(config_path("foo.rc", out, sizeof out, err, sizeof err) != NULL &&
              strcmp(out, "foo.rc") == 0, "config_path honours an explicit path");
        check(config_path(NULL, out, sizeof out, err, sizeof err) != NULL &&
              strstr(out, "/mtop/mtoprc") != NULL,
              "config_path builds the default location");
        {
            char tiny[8];

            check(config_path("a/long/path/name", tiny, sizeof tiny, err,
                              sizeof err) == NULL &&
                  strstr(err, "too long") != NULL,
                  "config_path rejects a path that does not fit");
        }
        unsetenv("XDG_CONFIG_HOME");
        unsetenv("HOME");
        check(config_path(NULL, out, sizeof out, err, sizeof err) == NULL &&
              strstr(err, "XDG_CONFIG_HOME") != NULL,
              "config_path reports a missing location");
        setenv("XDG_CONFIG_HOME", dir, 1);

        /* Keep comments, blank lines, unknown keys and CRLF; replace the
         * first key, drop its duplicates, remove a NULL value's key. */
        join(path, sizeof path, dir, "save.rc");
        check(write_file(path,
            "# keep this comment\r\n"
            "delay = 9\r\n"
            "layout = \"vsplit(40%, cpu)\"\r\n"
            "theme = dark\r\n"
            "columns = pid user  \r\n"
            "\r\n"
            "theme = light\r\n") == 0, "write save.rc");
        {
            static const char *const keys[] = {
                "delay", "layout", "theme", "sort", "mouse"
            };
            static const char *const values[] = {
                "1.5", "vsplit(10%, cpu)", "a b # c\\d", NULL, "on"
            };

            check(config_write_keys(path, keys, values, 5, err,
                                   sizeof err) == 0, "write keys");
        }
        check(read_file(path, out, sizeof out) >= 0, "read saved file");
        check_str(out,
            "# keep this comment\r\n"
            "delay = 1.5\r\n"
            "layout = vsplit(10%, cpu)\r\n"
            "theme = \"a b # c\\\\d\"\r\n"
            "columns = pid user  \r\n"
            "\r\n"
            "mouse = on\r\n",
            "save keeps every other byte and drops duplicates");
        config_defaults(&c);
        check(config_load(&c, path, err, sizeof err) == 0, "load saved file");
        check_str(c.theme, "a b # c\\d", "quoted/escaped theme round-trips");
        check_str(c.layout, "vsplit(10%, cpu)", "layout round-trips");
        check(c.delay == 1.5, "delay round-trips");
        check(c.sort[0] == '\0', "NULL removed the missing key silently");
        check(c.mouse == CONFIG_ON, "missing key appended with CRLF");

        /* An unknown key is not our business: it survives untouched. */
        join(path, sizeof path, dir, "keep.rc");
        check(write_file(path, "# c\nunknown_key = keep  \ntheme = dark\n") == 0,
              "write keep.rc");
        {
            static const char *const keys[] = { "theme" };
            static const char *const values[] = { "light" };

            check(config_write_keys(path, keys, values, 1, err,
                                   sizeof err) == 0, "write keep.rc keys");
        }
        check(read_file(path, out, sizeof out) >= 0, "read keep.rc");
        check_str(out, "# c\nunknown_key = keep  \ntheme = light\n",
                  "unknown keys survive byte for byte");

        /* A file without a final newline gets one before appended keys. */
        join(path, sizeof path, dir, "append.rc");
        check(write_file(path, "columns = pid") == 0, "write append.rc");
        {
            static const char *const keys[] = { "delay", "sort" };
            static const char *const values[] = { "3", "cpu" };

            check(config_write_keys(path, keys, values, 2, err,
                                   sizeof err) == 0, "append keys");
        }
        check(read_file(path, out, sizeof out) >= 0, "read appended file");
        check_str(out, "columns = pid\ndelay = 3\nsort = cpu\n",
                  "append adds a newline first and keeps the file end style");

        /* NULL removes the first occurrence and every duplicate. */
        join(path, sizeof path, dir, "remove.rc");
        check(write_file(path, "# c\nsort = cpu\nsort = mem\ntheme = dark\n") == 0,
              "write remove.rc");
        {
            static const char *const keys[] = { "sort" };
            static const char *const values[] = { NULL };

            check(config_write_keys(path, keys, values, 1, err,
                                   sizeof err) == 0, "remove key");
        }
        check(read_file(path, out, sizeof out) >= 0, "read removed file");
        check_str(out, "# c\ntheme = dark\n", "NULL removes all occurrences");

        /* Values that need quoting must load back exactly. */
        {
            static const char *const tricky[] = {
                " leading", "trailing ", "#hash", "a\"b\\c", "back\\slash",
                "with spaces", "\"quoted\""
            };
            size_t k;

            join(path, sizeof path, dir, "round.rc");
            for (k = 0; k < sizeof tricky / sizeof tricky[0]; k++) {
                static const char *const keys[] = { "user" };
                const char *values[] = { tricky[k] };
                char name[64];

                snprintf(name, sizeof name, "round-trip %s", tricky[k]);
                if (config_write_keys(path, keys, values, 1, err,
                                      sizeof err) != 0) {
                    check(0, name);
                    continue;
                }
                config_defaults(&c);
                if (config_load(&c, path, err, sizeof err) != 0) {
                    check(0, name);
                    continue;
                }
                check_str(c.user, tricky[k], name);
                unlink(path);
            }
        }

        /* New file: 0600. Existing file: keep its mode. */
        join(path, sizeof path, dir, "mode.rc");
        {
            static const char *const keys[] = { "delay" };
            static const char *const values[] = { "2" };

            unlink(path);
            check(config_write_keys(path, keys, values, 1, err,
                                   sizeof err) == 0, "create new config file");
            check(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600,
                  "new config file is 0600");
            check(chmod(path, 0640) == 0, "chmod saved file");
            check(config_write_keys(path, keys, values, 1, err,
                                   sizeof err) == 0, "rewrite config file");
            check(stat(path, &st) == 0 && (st.st_mode & 0777) == 0640,
                  "rewrite keeps the file mode");
        }

        /* Missing directories are created 0700. */
        join(path, sizeof path, dir, "deep/mtop/mtoprc");
        {
            static const char *const keys[] = { "delay" };
            static const char *const values[] = { "2" };
            char parent[512];

            check(config_write_keys(path, keys, values, 1, err,
                                   sizeof err) == 0, "create missing directories");
            join(parent, sizeof parent, dir, "deep");
            check(stat(parent, &st) == 0 && (st.st_mode & 0777) == 0700,
                  "created directory is 0700");
            join(parent, sizeof parent, dir, "deep/mtop");
            check(stat(parent, &st) == 0 && (st.st_mode & 0777) == 0700,
                  "nested created directory is 0700");
        }

        /* A symlinked mtoprc keeps being a symlink; its target is rewritten. */
        {
            static const char *const keys[] = { "delay" };
            static const char *const values[] = { "4.5" };
            char real[512], link[512];

            join(real, sizeof real, dir, "real.rc");
            join(link, sizeof link, dir, "link.rc");
            unlink(link);
            check(write_file(real, "delay = 1\n") == 0, "write symlink target");
            check(symlink(real, link) == 0, "make mtoprc symlink");
            check(config_write_keys(link, keys, values, 1, err,
                                   sizeof err) == 0, "write through symlink");
            check(lstat(link, &st) == 0 && S_ISLNK(st.st_mode),
                  "mtoprc stays a symlink");
            check(read_file(real, out, sizeof out) >= 0, "read symlink target");
            check_str(out, "delay = 4.5\n", "symlink target rewritten");
        }

        /* A path that is not a regular file is refused before any temporary
         * file exists, so the (formerly uninitialised) cleanup unlink must
         * never run. */
        {
            static const char *const keys[] = { "delay" };
            static const char *const values[] = { "7" };
            char directory[512];

            join(directory, sizeof directory, dir, "not-a-file");
            check(mkdir(directory, 0700) == 0, "make a directory target");
            check(config_write_keys(directory, keys, values, 1, err,
                                   sizeof err) != 0 &&
                  strstr(err, "not a regular file") != NULL,
                  "directory target is refused cleanly");
            check(stat(directory, &st) == 0 && S_ISDIR(st.st_mode),
                  "directory target is not unlinked");
            check(config_write_keys("/dev/null", keys, values, 1, err,
                                   sizeof err) != 0 &&
                  strstr(err, "not a regular file") != NULL,
                  "device target is refused cleanly");
            check(access("/dev/null", F_OK) == 0, "device target is untouched");
            rmdir(directory);
        }

        /* A target owned by another uid is refused before it is opened,
         * even when the caller is privileged enough to write it. */
        if (geteuid() != 0 && stat("/etc/passwd", &st) == 0 &&
            S_ISREG(st.st_mode) && st.st_uid != geteuid()) {
            static const char *const keys[] = { "delay" };
            static const char *const values[] = { "7" };

            check(config_write_keys("/etc/passwd", keys, values, 1, err,
                                   sizeof err) != 0 &&
                  strstr(err, "refusing to write") != NULL &&
                  strstr(err, "owned by uid") != NULL,
                  "foreign-owned target is refused");
        } else {
            printf("skip foreign-owner test (running as its owner)\n");
        }

        /* Read-only directory: fail cleanly and leave the original intact. */
        if (geteuid() != 0) {
            static const char *const keys[] = { "delay" };
            static const char *const values[] = { "9" };
            char ro[512], file[512];

            join(ro, sizeof ro, dir, "ro");
            check(mkdir(ro, 0755) == 0, "create read-only directory");
            join(file, sizeof file, ro, "mtoprc");
            check(write_file(file, "delay = 1\n") == 0, "write read-only file");
            check(chmod(ro, 0555) == 0, "make directory read-only");
            check(config_write_keys(file, keys, values, 1, err,
                                   sizeof err) != 0,
                  "read-only directory is an error");
            check(strstr(err, "cannot create a temporary file") != NULL,
                  "read-only error is explicit");
            check(read_file(file, out, sizeof out) >= 0, "read original file");
            check_str(out, "delay = 1\n", "original file is untouched");
            check(chmod(ro, 0755) == 0, "restore directory mode");
            unlink(file);
            rmdir(ro);
        } else {
            printf("skip write error in a read-only directory (running as root)\n");
        }
    }

    /* Clean up the files we created. */
    join(path, sizeof path, dir, "home/.config/mtop/mtoprc");
    unlink(path);
    join(path, sizeof path, dir, "home/.config");
    rmdir(path);
    join(path, sizeof path, dir, "home");
    rmdir(path);
    join(path, sizeof path, dir, "mtop/mtoprc");
    unlink(path);
    join(path, sizeof path, dir, "mtop");
    rmdir(path);
    join(path, sizeof path, dir, "valid.rc");
    unlink(path);
    join(path, sizeof path, dir, "badkey.rc");
    unlink(path);
    join(path, sizeof path, dir, "badvalue.rc");
    unlink(path);
    join(path, sizeof path, dir, "badline.rc");
    unlink(path);
    join(path, sizeof path, dir, "quote.rc");
    unlink(path);
    join(path, sizeof path, dir, "save.rc");
    unlink(path);
    join(path, sizeof path, dir, "append.rc");
    unlink(path);
    join(path, sizeof path, dir, "keep.rc");
    unlink(path);
    join(path, sizeof path, dir, "remove.rc");
    unlink(path);
    join(path, sizeof path, dir, "mode.rc");
    unlink(path);
    join(path, sizeof path, dir, "link.rc");
    unlink(path);
    join(path, sizeof path, dir, "real.rc");
    unlink(path);
    join(path, sizeof path, dir, "deep/mtop/mtoprc");
    unlink(path);
    join(path, sizeof path, dir, "deep/mtop");
    rmdir(path);
    join(path, sizeof path, dir, "deep");
    rmdir(path);
    rmdir(dir);

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
