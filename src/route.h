#pragma once

#include <stdbool.h>
#include <stdckdint.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#define SINK_NAME "tonewood"
#define OUTPUT_NAME SINK_NAME ".out"
#define ROUTE_MODE SINK_NAME ".mode"
#define FOLLOW_STATE SINK_NAME ".follow"
#define ROUTE_PROTOCOL SINK_NAME ".protocol"
#define ROUTE_MODULES SINK_NAME ".modules"
#define FOLLOW_HELPER SINK_NAME ".helper"

enum { FOLLOW_STATE_BYTES = 16 };

/* Borrow the state suffix only after both unsigned fields fit. A saturated
 * generation or serial could otherwise alias a different binding. */
static inline const char *parse_follow_state(const char *text, uint64_t *generation, uint64_t *target)
{
    uint64_t fields[2] = {0};
    for (unsigned i = 0; i < 2; i++) {
        const char *start = text;
        while (*text >= '0' && *text <= '9') {
            if (ckd_mul(&fields[i], fields[i], 10) || ckd_add(&fields[i], fields[i], *text - '0'))
                return NULL;
            text++;
        }
        if (text == start || *text != ':') return NULL;
        text++;
    }
    size_t n = strspn(text, "abcdefghijklmnopqrstuvwxyz");
    if (!n || n >= FOLLOW_STATE_BYTES || text[n]) return NULL;
    *generation = fields[0];
    *target = fields[1];
    return text;
}

/* Private directory component; '~' separates nonempty technical identifiers. */
#define OUTPUT_CHARS "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:+-"
enum { OUTPUT_BYTES = 256 };

/* Resolve private engine components beside the real executable, not via
 * PATH or the working directory. An empty name gives the directory. */
static inline bool sibling_path(char *path, size_t size, const char *name)
{
    ssize_t n = readlink("/proc/self/exe", path, size);
    if (n <= 0 || (size_t)n >= size) return false;
    path[n] = 0;
    char *slash = strrchr(path, '/');
    if (!slash || (size_t)(slash - path) + 1 + strlen(name) >= size) return false;
    strcpy(slash + 1, name);
    return true;
}
