#pragma once

#include <pipewire/pipewire.h>

/* One command. Proxies and their hooks belong to the disposable PW context. */
struct applications {
    struct pw_registry *registry;
    struct pw_metadata *metadata;
    struct spa_hook globals, changes;
    struct pw_properties *active, *excluded;
    uint32_t id;
    bool failed;
};

bool applications_bind(struct applications *apps, struct pw_registry *registry);
bool applications_request(struct applications *apps, int argc, char **argv);
bool applications_print(struct applications *apps);
