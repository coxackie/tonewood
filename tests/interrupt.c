/* Stop only the fault-injection controller, not the server or the DSP. */
#define _GNU_SOURCE
#include "../src/transition.h"
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int __real_rename(const char *from, const char *to);
int __real_submit(struct pw_node *node, const struct graphs *g, unsigned changed);
void __real_reset_progress(struct progress *p);

void __wrap_reset_progress(struct progress *p)
{
    if (getenv("STOP_AFTER_RAMP"))
        raise(SIGSTOP); /* After ramp readback, before counting completed cycles. */
    __real_reset_progress(p);
}

int __wrap_submit(struct pw_node *node, const struct graphs *g, unsigned changed)
{
    static bool ramp;
    if (!changed && (getenv("STOP_REFRESH") || (getenv("FOLLOW_FAULT") && !unlink("/tmp/stop-refresh"))))
        raise(SIGSTOP);
    if (ramp && changed == (1u << TRIM))
        raise(SIGSTOP); /* The temporary graph is still installed. */
    ramp = strcmp(g->marker[TRIM], "fade") == 0;
    return __real_submit(node, g, changed);
}

int __wrap_rename(const char *from, const char *to)
{
    if (strcmp(to, "selection") == 0) {
        if (getenv("FAIL_SELECTION")) {
            errno = ENOSPC;
            return -1;
        }
        if (!getenv("FOLLOW_FAULT") || !unlink("/tmp/stop-commit")) raise(SIGSTOP);
    }
    return __real_rename(from, to);
}
