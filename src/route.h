#pragma once

#include <stdbool.h>
#include <string.h>
#include <unistd.h>

#define SINK_NAME "tonewood"
#define OUTPUT_NAME SINK_NAME ".out"
#define ROUTE_MODE SINK_NAME ".mode"
#define FOLLOW_STATE SINK_NAME ".follow"
#define ROUTE_PROTOCOL SINK_NAME ".protocol"
#define ROUTE_MODULES SINK_NAME ".modules"
#define FOLLOW_HELPER SINK_NAME ".helper"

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
