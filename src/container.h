/*
 * container.h - container names from Docker and Podman, resolved from a
 * hex container id (12 to 64 characters, prefix match). Everything is
 * optional and read-only: unknown ids simply give "".
 *
 * The buffer-based parsers are exposed for tests and take an explicit
 * length, so they never read past the given bytes.
 */
#ifndef MTOP_CONTAINER_H
#define MTOP_CONTAINER_H

#include <stddef.h>

#define CONTAINER_ID_MAX 64
#define CONTAINER_NAME_MAX 63
#define CONTAINER_KIND_MAX 16

/* One id/name pair as found in a source. */
typedef struct {
    char id[CONTAINER_ID_MAX + 1];
    char name[CONTAINER_NAME_MAX + 1];
} container_entry_t;

/*
 * Name of a container by hex id (12..64 chars). A shorter prefix of at
 * least 12 chars matches an entry's full id. Returns "" when unknown.
 * The returned pointer stays valid until the next container_name() call
 * or container_free().
 */
const char *container_name(const char *id);

/* Release the cache and the reload timestamp. */
void container_free(void);

/*
 * Parse a Docker /containers/json JSON array (top-level "Id" and
 * "Names":["/name"] only). Returns the number of entries stored (up to
 * max), or -1 on malformed, truncated or hostile input.
 */
int container_parse_docker(const char *buf, size_t len,
                           container_entry_t *out, int max);

/*
 * Parse a Podman containers.json JSON array (top-level "id" and
 * "names":["x"] only). Same return convention as container_parse_docker().
 */
int container_parse_podman(const char *buf, size_t len,
                           container_entry_t *out, int max);

/*
 * Decode the body of an HTTP/1.x response (headers and optional chunked
 * transfer encoding) into out. Returns the body length written, or -1 when
 * the headers or chunk framing are invalid/truncated.
 */
long container_http_body(const char *buf, size_t len, char *out, size_t cap);

/*
 * Extract the container kind and full id from a /proc/<pid>/cgroup text
 * (same tags as the process detail's container detection). Returns 1 when
 * a container tag was found, 0 otherwise.
 */
int container_parse_cgroup(const char *s, char *kind, size_t kindcap,
                           char *id, size_t idcap);

/* Test hook: replace the clock; NULL restores mono(). */
void container_set_clock(double (*now)(void));

/* Test hook: override the Docker socket path; NULL restores the default. */
void container_set_docker_socket(const char *path);

#endif /* MTOP_CONTAINER_H */
