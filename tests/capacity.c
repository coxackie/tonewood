/* Trace and fault production graph submissions without replacing any stage. */
#define _GNU_SOURCE
#include "../src/effects.h"
#include <spa/param/props.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct session;
static int test_iterate(struct session *s, int timeout);
static bool start_playback;

/* The submission mask cannot show the order of keys within a single bypass.
 * Inspect the actual serialized clears, then forward the original Props. */
static int clear_all(void *data, uint32_t id, uint32_t flags, const struct spa_pod *pod)
{
    const struct spa_pod_prop *params = spa_pod_find_prop(pod, NULL, SPA_PROP_params);
    assert(id == SPA_PARAM_Props && params);
    struct spa_pod_parser parser;
    struct spa_pod_frame frame;
    spa_pod_parser_pod(&parser, &params->value);
    assert(spa_pod_parser_push_struct(&parser, &frame) == 0);
    unsigned seen = 0, slot;
    const char *key;
    while (spa_pod_parser_get_string(&parser, &key) == 0) {
        char extra;
        struct spa_pod *value;
        assert(sscanf(key, "audioconvert.filter-graph.%u%c", &slot, &extra) == 1 && slot < GRAPH_SLOTS);
        assert(spa_pod_parser_get_pod(&parser, &value) == 0 && value->type == SPA_TYPE_None);
        unsigned stage = stage_at_slot[slot];
        assert(!(seen & (1u << stage)));
        seen |= 1u << stage;
        if (stage == TRIM) assert(seen == (ALL_SLOTS ^ (1u << LIMITER)));
        if (stage == LIMITER) assert(seen == ALL_SLOTS);
    }
    assert(seen == ALL_SLOTS);
    return pw_node_set_param((struct pw_node *)data, id, flags, pod);
}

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
        if (changed == ALL_SLOTS) {
            static const struct pw_node_methods methods = { .version = PW_VERSION_NODE_METHODS, .set_param = clear_all };
            struct spa_interface sink = SPA_INTERFACE_INIT(PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, &methods, node);
            return submit((struct pw_node *)&sink, g, changed);
        }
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
