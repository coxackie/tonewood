#pragma once

#include "outputs.h"

/* Main-loop owned. The loopback keeps its sink; only these two non-lingering
 * links can release the selected chain to a physical destination. */
struct endpoint {
    uint64_t serial;
    uint32_t node, in[2];
    char key[OUTPUT_BYTES];
    const char *hold;
};

struct leg {
    struct follower *owner;
    struct pw_link *link;
    struct spa_hook hook;
    uint32_t id;
    bool negotiated;
};

struct follower {
    struct outputs outputs;
    struct pw_core *core;
    struct pw_loop *loop;
    struct spa_source *deadline, *recheck;
    struct input *ports;
    struct endpoint target;
    struct leg legs[2];
    uint64_t serial, generation, job;
    uint32_t cookie, sink, output, out[2];
    pid_t child;
    int sync, helper_fd;
    const char *state;
    bool stopped, interrupted;
};

bool follow_init(struct follower *f, struct pw_loop *loop);
void follow_start(struct follower *f, struct pw_core *core, uint32_t cookie);
bool follow_added(struct follower *f, uint32_t id, const char *type, const struct spa_dict *props);
void follow_removed(struct follower *f, uint32_t id);
void follow_done(struct follower *f, int seq);
void follow_clear(struct follower *f);
