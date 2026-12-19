#pragma once

#include "effects.h"

/* Bound only during a trim ramp or detached handoff check, never in the host. */
struct progress {
    struct spa_hook hook;
    uint32_t sink, rate, frames;
    int64_t after;
    bool lost;
};

bool watch_cycles(struct progress *p, struct pw_core *core, struct pw_registry *registry, uint32_t id);
void reset_progress(struct progress *p);
bool make_ramp(struct graphs *graphs, float start, float stop);
