/* Inject a missed default notification on the private PipeWire server. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdlib.h>
#include <pipewire/pipewire.h>
#include <pipewire/extensions/metadata.h>

struct probe {
    struct pw_main_loop *loop;
    struct pw_core *core;
    struct pw_registry *registry;
    const char *value;
    int sync;
};

static void done(void *data, uint32_t id, int seq)
{
    struct probe *p = data;
    if (id == PW_ID_CORE && seq == p->sync)
        pw_main_loop_quit(p->loop);
}

static void added(void *data, uint32_t id, uint32_t permissions, const char *type,
                  uint32_t version, const struct spa_dict *props)
{
    struct probe *p = data;
    (void)permissions;
    (void)version;
    if (!props || !spa_streq(type, PW_TYPE_INTERFACE_Metadata) ||
        !spa_streq(spa_dict_lookup(props, PW_KEY_METADATA_NAME), "default"))
        return;

    /* Exported metadata can withhold changes from existing listeners
     * while a new bind is pending. Order both in the same batch. */
    struct pw_metadata *m = pw_registry_bind(p->registry, id, type, PW_VERSION_METADATA, 0);
    assert(m && pw_metadata_set_property(m, 0, "default.audio.sink", "Spa:String:JSON", p->value) >= 0);
    assert(pw_registry_bind(p->registry, id, type, PW_VERSION_METADATA, 0));
    p->sync = pw_core_sync(p->core, PW_ID_CORE, 0);
    assert(p->sync >= 0);
}

int main(int argc, char **argv)
{
    if (argc != 3 || !spa_streq(argv[1], "overlap") ||
        !spa_streq(getenv("PIPEWIRE_RUNTIME_DIR"), "/run/phase1") ||
        !spa_streq(getenv("PIPEWIRE_REMOTE"), "phase1"))
        return 1;
    struct probe p = {.value = argv[2], .sync = -1};
    static const struct pw_core_events core_events = {.version = PW_VERSION_CORE_EVENTS, .done = done};
    static const struct pw_registry_events events = {.version = PW_VERSION_REGISTRY_EVENTS, .global = added};
    struct spa_hook core_hook = {0}, registry_hook = {0};
    pw_init(NULL, NULL);
    p.loop = pw_main_loop_new(NULL);
    assert(p.loop);
    struct pw_context *context = pw_context_new(pw_main_loop_get_loop(p.loop), NULL, 0);
    assert(context);
    p.core = pw_context_connect(context, NULL, 0);
    assert(p.core && pw_core_add_listener(p.core, &core_hook, &core_events, &p) >= 0);
    p.registry = pw_core_get_registry(p.core, PW_VERSION_REGISTRY, 0);
    assert(p.registry && pw_registry_add_listener(p.registry, &registry_hook, &events, &p) >= 0);
    assert(pw_main_loop_run(p.loop) >= 0);
    pw_context_destroy(context);
    pw_main_loop_destroy(p.loop);
    pw_deinit();
    return 0;
}
