/* Trace and fault production graph submissions without replacing any stage. */
#define _GNU_SOURCE
#include "../src/effects.h"
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct session;
static int test_iterate(struct session *s, int timeout);
static bool start_playback;

static int test_submit(struct pw_node *node, const struct graphs *g, unsigned changed)
{
    static unsigned count;
    const char *activation = getenv("START_DURING_TRIM");
    if (changed || activation) {
        FILE *trace = fopen("/tmp/updates", "a");
        assert(trace && fprintf(trace, "%u\n", changed) > 0 && !fclose(trace));
    }
    if (changed) {
        if (activation && changed == (1u << TRIM)) {
            start_playback = true;
            if (!strcmp(activation, "missing")) return submit(node, &(struct graphs){0}, changed);
        }
        if (++count == 4 && getenv("INTERRUPT")) raise(SIGKILL);
        if (changed == (1u << LIMITER)) {
            if (getenv("NO_ACK")) return 0;
            if (getenv("MISSING")) return submit(node, &(struct graphs){0}, changed);
        }
    }
    return submit(node, g, changed);
}

#define submit test_submit
#define pw_loop_iterate(loop, timeout) test_iterate(s, timeout)
#include "../src/control.c"
#undef pw_loop_iterate

static int test_iterate(struct session *s, int timeout)
{
    int rc = pw_loop_iterate(s->loop, timeout);
    /* Deliver RUNNING in the same dispatch as the idle Props reply, as can
     * happen when the helper is descheduled before returning to readback. */
    if (rc >= 0 && start_playback && s->expected && s->done) {
        start_playback = false;
        assert(s->helper && !s->running && s->unlocked && !s->observed);
        assert(!close(creat("/tmp/idle-trim", 0600)));
        int64_t end = now_ms() + 2500;
        while (!s->running) assert(dispatch(s, end));
    }
    return rc;
}
