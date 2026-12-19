/* Trace and fault production graph submissions without replacing any stage. */
#define _GNU_SOURCE
#include "../src/effects.h"
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>


static int test_submit(struct pw_node *node, const struct graphs *g, unsigned changed)
{
    static unsigned count;
    if (changed) {
        FILE *trace = fopen("/tmp/updates", "a");
        assert(trace && fprintf(trace, "%u\n", changed) > 0 && !fclose(trace));
        if (++count == 4 && getenv("INTERRUPT")) raise(SIGKILL);
        if (changed == (1u << LIMITER)) {
            if (getenv("NO_ACK")) return 0;
            if (getenv("MISSING")) return submit(node, &(struct graphs){0}, changed);
        }
    }
    return submit(node, g, changed);
}

#define submit test_submit
#include "../src/control.c"
