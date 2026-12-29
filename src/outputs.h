#pragma once

#include "route.h"
#include <pipewire/pipewire.h>

/* Read-only bindings for discovery and control. Strings are borrowed
 * until the next dispatch. None of this information authorises a route. */
struct outputs {
    struct observation *items;
    struct pw_registry *registry;
    bool changed, resident;
    void (*notify)(struct outputs *outputs);
    void (*recheck)(struct outputs *outputs, bool schedule);
};

void observe_output(struct outputs *outputs, struct pw_registry *registry, uint32_t id,
                    const char *type, uint32_t version, const struct spa_dict *props);
void forget_output(struct outputs *outputs, uint32_t id);
const char *default_sink(const struct outputs *outputs);
uint32_t effective_sink(const struct outputs *outputs, uint64_t *serial);

/* Only the resident observer subscribes to policy conflicts and formats. */
void refresh_default(struct outputs *outputs);
bool output_conflict(const struct outputs *outputs);
int32_t output_rate(const struct outputs *outputs, uint32_t id);
/* Copy a private storage key, or an empty string for an uncertain identity. */
void output_key(const struct outputs *outputs, uint32_t id, char key[OUTPUT_BYTES]);
const char *connector(const struct outputs *outputs, uint32_t id);
enum pw_node_state output_state(const struct outputs *outputs, uint32_t id);
/* Do not mistake another filter's input for the end of a playback path. */
bool running_sink(const struct outputs *outputs, uint32_t id, uint64_t serial);
