/* Change the synthetic card after the first real adapter acknowledgement. */
#define _GNU_SOURCE
#include "../src/effects.h"
#include <assert.h>

struct session;
static int switch_connector(struct session *, struct pw_node *, const struct graphs *, unsigned);

#define submit(node, graphs, mask) switch_connector(s, node, graphs, mask)
#include "../src/control.c"
#undef submit

static int switch_connector(struct session *s, struct pw_node *node, const struct graphs *g, unsigned mask)
{
    static bool submitted;
    assert(!submitted && !*s->follow && s->running);
    submitted = true;
    int rc = submit(node, g, mask);
    assert(rc >= 0);
    int64_t end = now_ms() + 2500;
    while (!s->changed) assert(dispatch(s, end));

    /* fd 0 is the card's command pipe. Sending a byte alone does not prove
     * this controller received the new map, particularly for a switch back. */
    const char *ports = getenv("TEST_PORTS");
    char key[OUTPUT_BYTES];
    output_key(&s->outputs, s->destination_id, key);
    for (const char *p = ports; *p; p++) {
        const char *suffix = *p == 'L' ? "~lineout" : "~headphones";
        assert(!spa_streq(strrchr(key, '~'), suffix) && write(STDIN_FILENO, p, 1) == 1);
        end = now_ms() + 2500;
        do {
            assert(dispatch(s, end));
            output_key(&s->outputs, s->destination_id, key);
        } while (!spa_streq(strrchr(key, '~'), suffix));
    }
    printf("ports=%s\n", ports);
    return rc;
}
