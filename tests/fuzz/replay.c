/*
 * replay.c - portable regression runner for the fuzz harnesses.
 *
 * Feeds every seed corpus file and every crash regression through the same
 * functions libFuzzer uses. Built with the normal compiler (no clang/libFuzzer
 * needed) and run by `make test`, also under ASan/UBSan with
 * `make test BIN=./mtop-debug`.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_FILE (1u << 20)

void fuzz_guard_init(void);
int fuzz_guard_one(const uint8_t *data, size_t size);
void fuzz_layout_init(void);
int fuzz_layout_one(const uint8_t *data, size_t size);
void fuzz_config_init(void);
int fuzz_config_one(const uint8_t *data, size_t size);
void fuzz_proc_init(void);
int fuzz_proc_one(const uint8_t *data, size_t size);

typedef struct {
    const char *name;
    void (*init)(void);
    int (*one)(const uint8_t *, size_t);
} harness_t;

static const harness_t harnesses[] = {
    { "guard",  fuzz_guard_init,  fuzz_guard_one  },
    { "layout", fuzz_layout_init, fuzz_layout_one },
    { "config", fuzz_config_init, fuzz_config_one },
    { "proc",   fuzz_proc_init,   fuzz_proc_one   },
};

static int failures;

static int read_file(const char *path, uint8_t **out, size_t *len)
{
    FILE *f = fopen(path, "rb");
    struct stat st;
    uint8_t *buf;
    size_t n;

    if (!f)
        return -1;
    if (fstat(fileno(f), &st) != 0 || st.st_size < 0 ||
        (unsigned long long)st.st_size > MAX_FILE) {
        fclose(f);
        return -1;
    }
    buf = malloc((size_t)st.st_size + 1);
    if (!buf) {
        fclose(f);
        return -1;
    }
    n = fread(buf, 1, (size_t)st.st_size, f);
    fclose(f);
    if (n != (size_t)st.st_size) {
        free(buf);
        return -1;
    }
    buf[n] = 0;
    *out = buf;
    *len = n;
    return 0;
}

static void run_dir(const harness_t *h, const char *kind, const char *dir,
                    int *ran)
{
    DIR *d = opendir(dir);
    struct dirent *de;

    if (!d)
        return;
    while ((de = readdir(d)) != NULL) {
        char path[1024];
        uint8_t *buf;
        size_t len;

        if (de->d_name[0] == '.')
            continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, de->d_name) >=
            (int)sizeof path)
            continue;
        if (read_file(path, &buf, &len) != 0)
            continue;
        (*ran)++;
        h->one(buf, len);
        free(buf);
    }
    closedir(d);
    printf("ok   %-6s %-11s %s\n", h->name, kind, dir);
}

int main(void)
{
    size_t i;
    int total = 0;

    for (i = 0; i < sizeof harnesses / sizeof harnesses[0]; i++) {
        const harness_t *h = &harnesses[i];
        char dir[512];
        int ran = 0;

        h->init();
        snprintf(dir, sizeof dir, "tests/fuzz/corpus/%s", h->name);
        run_dir(h, "corpus", dir, &ran);
        snprintf(dir, sizeof dir, "tests/fuzz/regressions/%s", h->name);
        run_dir(h, "regressions", dir, &ran);
        if (ran == 0) {
            fprintf(stderr, "FAIL %s: no corpus files found\n", h->name);
            failures++;
        }
        total += ran;
    }
    if (failures) {
        fprintf(stderr, "fuzz replay: %d failure(s)\n", failures);
        return 1;
    }
    printf("fuzz replay: %d inputs\n", total);
    return 0;
}
