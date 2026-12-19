/* One process, one server connection, one temporary stereo loopback. */
#define _POSIX_C_SOURCE 200809L
#include <pipewire/impl.h>
#include <pipewire/extensions/metadata.h>
#include <dlfcn.h>
#include <inttypes.h>
#include <limits.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "route.h"
#include "effects.h"
#include "follow.h"

struct channel {
    uint32_t source, destination, link;
};

struct host {
    struct pw_main_loop *loop;
    struct pw_core *core;
    struct pw_registry *registry;
    struct spa_hook core_listener, registry_listener, module_listener;
    struct spa_source *deadline;
    struct channel left, right;
    struct follower *follow;
    uint32_t cookie, target, sink, output, filters;
    unsigned modules;
    uint64_t serial;
    int sync;
    bool device, matched, started, stopped;
    const char *error;
    char **initial;
};

static void fail(struct host *h, const char *reason)
{
    if (!h->error)
        h->error = reason;
    pw_main_loop_quit(h->loop);
}

static void finish(void *data, uint64_t expirations)
{
    (void)expirations;
    pw_main_loop_quit(data);
}

static void stop(void *data, int signal_number)
{
    struct host *h = data;
    (void)signal_number;
    if (h->stopped)
        return;
    h->stopped = true;
    if (h->follow) h->follow->stopped = true;
    /* Switch to explicit-only matching before removing the sink. WirePlumber
     * can then move players without pausing them. Disabling the filter itself
     * would immediately tear down our pinned playback links. */
    if (!h->error && h->filters && h->sink && (h->follow || (h->device && h->left.link && h->right.link))) {
        struct pw_metadata *m = pw_registry_bind(h->registry, h->filters, PW_TYPE_INTERFACE_Metadata,
                                                 PW_VERSION_METADATA, 0);
        struct pw_loop *loop = pw_main_loop_get_loop(h->loop);
        struct spa_source *timer = pw_loop_add_timer(loop, finish, h->loop);
        struct timespec grace = {.tv_nsec = 150 * SPA_NSEC_PER_MSEC};
        if (m && timer && pw_loop_update_timer(loop, timer, &grace, NULL, false) >= 0 &&
            pw_metadata_set_property(m, h->sink, "filter.smart.target", "Spa:String:JSON",
                                     "{ \"object.id\": -1 }") >= 0)
            return;
    }
    pw_main_loop_quit(h->loop);
}

static void timeout(void *data, uint64_t expirations)
{
    (void)expirations;
    fail(data, "timed out waiting for stereo routing");
}

static void destroyed(void *data)
{
    fail(data, "loopback disconnected");
}

static void core_error(void *data, uint32_t id, int seq, int res, const char *message)
{
    (void)seq;
    /* A disappearing destination can retire both link resources before our
     * destroy requests arrive. ENOENT is not a lost server connection. */
    struct host *h = data;
    if (id == PW_ID_CORE && !(h->follow && res == -ENOENT)) {
        fprintf(stderr, "PipeWire (%d): %s\n", res, message);
        fail(data, "server connection failed");
    }
}

static void core_info(void *data, const struct pw_core_info *info)
{
    struct host *h = data;
    h->matched = info->cookie == h->cookie;
    if (!h->matched)
        fail(h, "server instance changed");
}

static void port_added(struct host *h, uint32_t id, const struct spa_dict *props)
{
    uint32_t node;
    if (!spa_atou32(spa_dict_lookup(props, PW_KEY_NODE_ID), &node, 10))
        return;
    const char *direction = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
    bool source = node == h->output && spa_streq(direction, "out");
    if (!source && !(node == h->target && spa_streq(direction, "in")))
        return;
    const char *name = spa_dict_lookup(props, PW_KEY_AUDIO_CHANNEL);
    struct channel *ch = spa_streq(name, "FL") ? &h->left :
                         spa_streq(name, "FR") ? &h->right : NULL;
    if (!ch || (source ? ch->source : ch->destination))
        fail(h, "route is not stereo FL/FR");
    else if (source)
        ch->source = id;
    else
        ch->destination = id;
}

static void link_added(struct host *h, uint32_t id, const struct spa_dict *props)
{
    uint32_t node, src, dest;
    if (!spa_atou32(spa_dict_lookup(props, PW_KEY_LINK_OUTPUT_NODE), &node, 10) || node != h->output)
        return;
    if (!spa_atou32(spa_dict_lookup(props, PW_KEY_LINK_OUTPUT_PORT), &src, 10) ||
        !spa_atou32(spa_dict_lookup(props, PW_KEY_LINK_INPUT_PORT), &dest, 10)) {
        fail(h, "unknown playback ports");
        return;
    }
    struct channel *ch = src == h->left.source ? &h->left : &h->right;
    if (ch->source != src || ch->destination != dest || ch->link) {
        fail(h, "unexpected playback link");
        return;
    }
    ch->link = id;
    if (h->left.link && h->right.link)
        pw_loop_destroy_source(pw_main_loop_get_loop(h->loop), h->deadline);
}

static void added(void *data, uint32_t id, uint32_t permissions, const char *type,
                  uint32_t version, const struct spa_dict *props)
{
    struct host *h = data;
    uint32_t node;
    if (!props)
        return;
    if (spa_streq(type, PW_TYPE_INTERFACE_Metadata) && version >= PW_VERSION_METADATA &&
        (permissions & PW_METADATA_PERM_MASK) == PW_METADATA_PERM_MASK &&
        spa_streq(spa_dict_lookup(props, PW_KEY_METADATA_NAME), "filters")) {
        h->filters = id;
    } else if (spa_streq(type, PW_TYPE_INTERFACE_Node)) {
        const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        uint64_t serial;
        if (spa_streq(name, SINK_NAME) || spa_streq(name, OUTPUT_NAME)) {
            struct pw_proxy *client = (struct pw_proxy *)pw_core_get_client(h->core);
            if (!h->started || !client ||
                !spa_atou32(spa_dict_lookup(props, PW_KEY_CLIENT_ID), &node, 10) ||
                node != pw_proxy_get_bound_id(client))
                fail(h, "effects node name already in use");
            else if (spa_streq(name, OUTPUT_NAME))
                h->output = id;
            else
                h->sink = id;
        } else if (spa_streq(spa_dict_lookup(props, PW_KEY_MEDIA_CLASS), "Audio/Sink") &&
                   spa_atou64(spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL), &serial, 10) &&
                   serial == h->serial) {
            h->target = id;
        }
    } else if (!h->follow && spa_streq(type, PW_TYPE_INTERFACE_Port)) {
        port_added(h, id, props);
    } else if (!h->follow && spa_streq(type, PW_TYPE_INTERFACE_Link) && h->output) {
        link_added(h, id, props);
    }
    if (h->follow && !h->stopped) {
        struct follower *f = h->follow;
        f->sink = h->sink;
        f->output = h->output;
        if (PW_PERM_IS_R(permissions) && PW_PERM_IS_X(permissions))
            observe_output(&f->outputs, h->registry, id, type, version, props);
        if (!follow_added(f, id, type, props)) fail(h, "cannot observe system output");
        if (h->deadline && f->sink && f->out[0] && f->out[1]) {
            pw_loop_destroy_source(pw_main_loop_get_loop(h->loop), h->deadline);
            h->deadline = NULL;
        }
    }
}

static void removed(void *data, uint32_t id)
{
    struct host *h = data;
    if (id == h->filters)
        h->filters = 0;
    if (h->follow && !h->stopped) follow_removed(h->follow, id);
    if (id == h->target || id == h->sink || id == h->output ||
        id == h->left.destination || id == h->right.destination ||
        id == h->left.source || id == h->right.source || id == h->left.link || id == h->right.link)
        fail(h, "selected route disappeared");
}

/* The controller passes only enabled values and a private IR basename,
 * never arbitrary module properties. Install the slots before publishing
 * the sink: policy may move an already-playing stream to it immediately. */
static bool initial_slots(char **values, char *props, size_t size, unsigned modules)
{
    struct chain c = {0};
    if (!spa_atof(values[0], &c.trim) || !spa_atof(values[1], &c.preamp_db) ||
        strlen(values[2]) >= sizeof c.bands || strlen(values[3]) >= sizeof c.impulse ||
        strlen(values[5]) >= sizeof c.stereo || !spa_atof(values[11], &c.graphic_preamp_db) ||
        strlen(values[12]) >= sizeof c.graphic_bands)
        return false;
    strcpy(c.bands, values[2]);
    strcpy(c.graphic_bands, values[12]);
    c.graphic_enabled = *c.graphic_bands != 0;
    strcpy(c.impulse, values[3]);
    strcpy(c.stereo, values[5]);
    if (*values[7]) {
        c.crossfeed = crossfeed_profile(values[7]);
        if (!c.crossfeed) return false;
        c.enabled |= 1u << CROSSFEED;
    }
    if (*values[8]) {
        if (!(modules & (1u << LIMITER)) || !set_ceiling(&c, values[8])) return false;
        c.enabled |= 1u << LIMITER;
    }
    if (*values[9]) {
        if (!(modules & (1u << BASS)) || !set_bass(&c, values[9])) return false;
        c.enabled |= 1u << BASS;
    }
    if (*values[10]) {
        if (!set_compression(&c, values[10])) return false;
        c.enabled |= 1u << COMPRESSION;
    }
    if (*values[13]) {
        if (!set_warmth(&c, values[13])) return false;
        c.warmth_enabled = true;
    }
    if (*c.stereo) c.enabled |= 1u << STEREO;
    if (c.trim) c.enabled |= 1u << TRIM;
    if (*c.bands) c.enabled |= 1u << EQ;
    if (*c.impulse) c.enabled |= 1u << IR;
    struct graphs g;
    uint32_t channels;
    if (!spa_atou32(values[4], &channels, 10) || !!channels != !!*c.impulse ||
        !spa_atou32(values[6], &c.ir_mix, 10) || !!channels != !!c.ir_mix || !graph_text(&c, &g, channels))
        return false;
    for (unsigned slot = 0; slot < GRAPH_SLOTS; slot++) {
        unsigned i = stage_at_slot[slot];
        if (!*g.text[i])
            continue;
        int n = snprintf(props, size, "audioconvert.filter-graph.%u = %s ", slot, g.text[i]);
        if (n < 0 || (size_t)n >= size)
            return false;
        props += n;
        size -= n;
    }
    return true;
}

static void enumerated(void *data, uint32_t id, int seq)
{
    static const struct pw_impl_module_events events = {
        .version = PW_VERSION_IMPL_MODULE_EVENTS, .destroy = destroyed,
    };
    struct host *h = data;
    if (id != PW_ID_CORE || h->error || h->stopped) return;
    if (h->started && h->follow) follow_done(h->follow, seq);
    if (seq != h->sync || h->started) return;
    if (!h->matched || (!h->follow && (!h->target || !h->left.destination || !h->right.destination))) {
        fail(h, "selected stereo sink not available");
        return;
    }
    /* Follow leaves player insertion to policy but owns the outgoing pair.
     * The two fixed modes instead pin playback to this session's serial. */
    char slots[sizeof(struct graphs) + 128], args[sizeof slots + 1024];
    slots[0] = '\0';
    if (h->initial && !initial_slots(h->initial, slots, sizeof slots, h->modules)) {
        fail(h, "invalid startup effects");
        return;
    }
    char match[128] = "", target[128] = "node.autoconnect = false";
    if (!h->follow) {
        snprintf(match, sizeof match, "filter.smart.target = { object.serial = \"%" PRIu64 "\" %s }",
                 h->serial, h->device ? "" : "object.id = -1");
        snprintf(target, sizeof target, "target.object = %" PRIu64 " node.dont-fallback = true node.dont-move = true", h->serial);
    }
    int n = snprintf(args, sizeof args,
        "node.description = \"" DISPLAY_NAME " (Audio Processing)\" "
        "capture.props = { node.name = " SINK_NAME " media.class = Audio/Sink "
        "audio.position = [ FL FR ] priority.session = 1 state.restore-props = false "
        ROUTE_MODE " = %s filter.smart = true filter.smart.targetable = true "
        "tonewood.exclusions = true "
        "%s %s} playback.props = { node.name = " OUTPUT_NAME " audio.position = [ FL FR ] "
        "%s node.passive = true node.linger = true stream.dont-remix = true "
        "state.restore-props = false state.restore-target = false }",
        h->follow ? "follow" : h->device ? "device" : "explicit", match, slots, target);
    if (n < 0 || (size_t)n >= sizeof args) {
        fail(h, "invalid loopback arguments");
        return;
    }
    struct pw_impl_module *module = pw_context_load_module(pw_core_get_context(h->core),
        "libpipewire-module-loopback", args, NULL);
    if (!module) {
        fail(h, "cannot load the loopback module");
        return;
    }
    h->started = true;
    pw_impl_module_add_listener(module, &h->module_listener, &events, h);
}

static int run(struct host *h, struct pw_context *context)
{
    static const struct pw_core_events core_events = {
        .version = PW_VERSION_CORE_EVENTS, .info = core_info, .done = enumerated, .error = core_error,
    };
    static const struct pw_registry_events registry_events = {
        .version = PW_VERSION_REGISTRY_EVENTS, .global = added, .global_remove = removed,
    };
    struct pw_loop *loop = pw_main_loop_get_loop(h->loop);
    struct timespec limit = {.tv_sec = 5};
    h->deadline = pw_loop_add_timer(loop, timeout, h);
    if (!h->deadline || pw_loop_update_timer(loop, h->deadline, &limit, NULL, false) < 0)
        return EXIT_FAILURE;
    /* Share the checked connection with the module: a new connection could
     * silently reach a restarted server with recycled serials. */
    struct pw_properties *props = pw_properties_new(ROUTE_PROTOCOL, ENGINE_PROTOCOL, NULL);
    if (!props) return EXIT_FAILURE;
    pw_properties_setf(props, ROUTE_MODULES, "%u", h->modules);
    if (h->follow) pw_properties_setf(props, FOLLOW_HELPER, "%d", h->follow->helper_fd);
    h->core = pw_context_connect(context, props, 0);
    if (!h->core) {
        perror("tonewood: cannot connect to PipeWire");
        return EXIT_FAILURE;
    }
    if (pw_context_set_object(context, PW_TYPE_INTERFACE_Core, h->core) < 0)
        return EXIT_FAILURE;
    h->registry = pw_core_get_registry(h->core, PW_VERSION_REGISTRY, 0);
    if (!h->registry || pw_core_add_listener(h->core, &h->core_listener, &core_events, h) < 0 ||
        pw_registry_add_listener(h->registry, &h->registry_listener, &registry_events, h) < 0)
        return EXIT_FAILURE;
    if (h->follow) follow_start(h->follow, h->core, h->cookie);
    h->sync = pw_core_sync(h->core, PW_ID_CORE, 0);
    int result = h->sync < 0 ? h->sync : pw_main_loop_run(h->loop);
    if (h->follow) follow_clear(h->follow);
    spa_hook_remove(&h->registry_listener);
    spa_hook_remove(&h->core_listener);
    if (h->error)
        fprintf(stderr, "tonewood: %s\n", h->error);
    return result >= 0 && h->stopped && !h->error ? EXIT_SUCCESS : EXIT_FAILURE;
}

/* Hold one reference under the exact absolute name used by the LADSPA
 * loader. PipeWire still owns every instance and frees it on graph removal. */
static void *retain_module(const char *name, const char *symbol)
{
    char path[PATH_MAX];
    if (!module_path(path, sizeof path, name)) return NULL;
    void *module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (module && !spa_streq(dlsym(module, symbol), ENGINE_PROTOCOL)) {
        dlclose(module);
        return NULL;
    }
    return module;
}

int main(int argc, char **argv)
{
    struct follower follow = {0};
    struct host h = {0};
    if (argc == 3 && spa_streq(argv[1], "--follow")) h.follow = &follow;
    if ((!h.follow && ((argc != 4 && argc != 18) || (!spa_streq(argv[1], "--explicit") && !spa_streq(argv[1], "--device")) ||
         strspn(argv[3], "0123456789") != strlen(argv[3]) || !spa_atou64(argv[3], &h.serial, 10) || !h.serial)) ||
        strspn(argv[2], "0123456789") != strlen(argv[2]) || !spa_atou32(argv[2], &h.cookie, 10)) {
        fprintf(stderr, "usage: %s --explicit|--device SERVER_COOKIE SINK_SERIAL | --follow SERVER_COOKIE\n", argv[0]);
        return EXIT_FAILURE;
    }
#ifdef __GLIBC__
    /* Keep large, short-lived graph buffers off the heap as graphs change.
     * Pin glibc's adaptive threshold only in this process, before any threads. */
    const char *tunables = getenv("GLIBC_TUNABLES");
    if ((!tunables || !strstr(tunables, "glibc.malloc.")) &&
        !getenv("MALLOC_MMAP_THRESHOLD_") && !getenv("MALLOC_MMAP_MAX_") &&
        !getenv("MALLOC_TRIM_THRESHOLD_") && !getenv("MALLOC_TOP_PAD_"))
        mallopt(M_MMAP_THRESHOLD, 128 * 1024);
#endif
    h.device = spa_streq(argv[1], "--device");
    h.initial = argc > 4 ? argv + 4 : NULL;
    /* A colon would turn one private directory into a LADSPA search list. */
    char directory[PATH_MAX];
    if (!sibling_path(directory, sizeof directory, "") || strchr(directory, ':'))
        strcpy(directory, "/dev/null");
    else if (strlen(directory) > 1)
        directory[strlen(directory) - 1] = 0; /* The loader adds its own slash. */
    if (setenv("LADSPA_PATH", directory, 1) < 0) return EXIT_FAILURE;
    /* Keep FFTW planner storage reachable between graph replacements. Only
     * this short-lived module host retains plugins, never the session manager. */
    if (setenv("PIPEWIRE_DLCLOSE", "false", 1) < 0)
        return EXIT_FAILURE;
    void *bass = retain_module("dynamic-bass.so", "bass_protocol");
    void *limiter = retain_module("sample-limiter.so", "limiter_protocol");
    if (bass) h.modules |= 1u << BASS;
    if (limiter) h.modules |= 1u << LIMITER;
    pw_init(NULL, NULL);
    int status = EXIT_FAILURE;
    h.loop = pw_main_loop_new(NULL);
    if (h.loop) {
        struct pw_loop *loop = pw_main_loop_get_loop(h.loop);
        /* Context creation can start module-rt. Its threads must inherit the
         * blocked signals so only the main loop handles shutdown. */
        bool signals = pw_loop_add_signal(loop, SIGTERM, stop, &h) &&
                       pw_loop_add_signal(loop, SIGINT, stop, &h) && (!h.follow || follow_init(h.follow, loop));
        struct pw_context *context = signals ? pw_context_new(loop, NULL, 0) : NULL;
        if (context) {
            status = run(&h, context);
            /* The context owns the connection and loopback, including DSP. */
            pw_context_destroy(context);
        }
        pw_main_loop_destroy(h.loop);
    }
    pw_deinit();
    if (limiter) dlclose(limiter);
    if (bass) dlclose(bass);
    return status;
}
