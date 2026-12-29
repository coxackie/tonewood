/* One native PipeWire command per invocation. Only an explicit watch stays subscribed. */
#define _GNU_SOURCE
#include "applications.h"
#include "autostart.h"
#include "effects.h"
#include "outputs.h"
#include "route.h"
#include "transition.h"
#include <pipewire/extensions/profiler.h>
#include <spa/param/format.h>
#include <spa/param/props.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <fcntl.h>
#include <inttypes.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdbit.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/pidfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

struct object {
    struct object *next;
    uint32_t id;
    enum { NODE, PORT, LINK } kind;
    struct pw_properties *props;
    /* Only `streams` binds players and their links. */
    struct pw_proxy *probe;
    uint32_t ports;
    bool identified, grouped, active;
};

struct session {
    struct pw_loop *loop;
    struct pw_core *core;
    struct pw_registry *registry;
    struct pw_node *sink, *destination;
    struct spa_hook core_hook, registry_hook, sink_hook, output_hook, client_hook, destination_hook;
    struct object *objects;
    struct outputs outputs;
    uint32_t pinned_id;
    char pinned_key[OUTPUT_BYTES];
    struct applications *apps;
    uint32_t cookie, sink_id, output_id, destination_id, client_id, pid, props_flags, profiler;
    struct progress progress;
    int32_t rate;
    uint64_t serial, output_serial, target;
    int seq, pidfd, lock, notify_fd;
    bool done, failed, bound, running, changed, unlocked, unknown, snapshot, streams;
    bool watching, untargeted, stale, helper, pending;
    bool updated, incompatible, supervised, import_error;
    uint32_t helper_fd, modules;
    char protocol[32];
    struct pw_client *watch_owner;
    uint64_t generation;
    char host[PATH_MAX], base[48], route[80], follow[FOLLOW_STATE_BYTES];
    const char *mode;
    const struct graphs *expected;
    unsigned observed;
};

static const char *prop(const struct object *o, const char *key)
{
    return pw_properties_get(o->props, key);
}

static uint32_t number(const struct object *o, const char *key)
{
    return pw_properties_get_uint32(o->props, key, PW_ID_ANY);
}

static uint64_t serial(const struct object *o)
{
    return pw_properties_get_uint64(o->props, PW_KEY_OBJECT_SERIAL, 0);
}

/* Ignore ordinary player and monitor churn. Sink ports can arrive after the
 * node, and a change of channel layout can change its eligibility. */
static void invalidate(struct session *s, const struct object *o)
{
    if (!s->watching || s->outputs.changed)
        return;
    if (o->kind == NODE) {
        const char *name = prop(o, PW_KEY_NODE_NAME);
        s->outputs.changed = spa_streq(prop(o, PW_KEY_MEDIA_CLASS), "Audio/Sink") ||
                             spa_streq(name, SINK_NAME) || spa_streq(name, OUTPUT_NAME);
        return;
    }
    if (o->kind == PORT && !spa_streq(prop(o, PW_KEY_PORT_DIRECTION), "in"))
        return;
    uint32_t id = number(o, o->kind == PORT ? PW_KEY_NODE_ID : PW_KEY_LINK_OUTPUT_NODE);
    for (struct object *node = s->objects; node; node = node->next)
        if (node->kind == NODE && node->id == id) {
            s->outputs.changed = o->kind == PORT ? spa_streq(prop(node, PW_KEY_MEDIA_CLASS), "Audio/Sink") :
                                                   spa_streq(prop(node, PW_KEY_NODE_NAME), OUTPUT_NAME);
            return;
        }
}

static void watch_state(void *data, const struct pw_client_info *info)
{
    struct session *s = data;
    if (info->props && spa_dict_lookup(info->props, FOLLOW_STATE)) s->outputs.changed = true;
}

static struct object *lookup(const struct session *s, uint32_t id)
{
    for (struct object *o = s->objects; o; o = o->next)
        if (o->id == id) return o;
    return NULL;
}

static bool playback(const struct object *o)
{
    return o && o->kind == NODE && spa_streq(prop(o, PW_KEY_MEDIA_CLASS), "Stream/Output/Audio");
}

static bool same_serial(const struct object *o, const struct spa_dict *props)
{
    uint64_t value;
    return props && spa_atou64(spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL), &value, 10) &&
           value && value == serial(o);
}

static void player_info(void *data, const struct pw_node_info *info)
{
    struct object *o = data;
    if (info->change_mask & PW_NODE_CHANGE_MASK_STATE) o->active = info->state == PW_NODE_STATE_RUNNING;
    if (info->change_mask & PW_NODE_CHANGE_MASK_OUTPUT_PORTS) o->ports = info->n_output_ports;
    if (!(info->change_mask & PW_NODE_CHANGE_MASK_PROPS)) return;
    const struct spa_dict *p = info->props;
    o->identified = false;
    if (info->id != o->id || !same_serial(o, p) ||
        !spa_streq(spa_dict_lookup(p, PW_KEY_MEDIA_CLASS), "Stream/Output/Audio")) return;
    o->grouped = spa_dict_lookup(p, PW_KEY_NODE_LINK_GROUP) != NULL;
    static const char *const keys[] = {PW_KEY_APP_NAME, PW_KEY_APP_ID, PW_KEY_APP_PROCESS_BINARY};
    for (unsigned i = 0; i < SPA_N_ELEMENTS(keys); i++)
        if (pw_properties_set(o->props, keys[i], spa_dict_lookup(p, keys[i])) < 0) return;
    o->identified = true;
}

static void link_info(void *data, const struct pw_link_info *info)
{
    struct object *o = data;
    if (info->change_mask & PW_LINK_CHANGE_MASK_PROPS) o->identified = same_serial(o, info->props);
    o->active = o->identified && info->state == PW_LINK_STATE_ACTIVE && info->id == o->id &&
                info->output_node_id == number(o, PW_KEY_LINK_OUTPUT_NODE) &&
                info->output_port_id == number(o, PW_KEY_LINK_OUTPUT_PORT) &&
                info->input_node_id == number(o, PW_KEY_LINK_INPUT_NODE) &&
                info->input_port_id == number(o, PW_KEY_LINK_INPUT_PORT);
}

static bool probe_stream(struct session *s, struct object *o)
{
    static const struct pw_node_events node = {.version = PW_VERSION_NODE_EVENTS, .info = player_info};
    static const struct pw_link_events link = {.version = PW_VERSION_LINK_EVENTS, .info = link_info};
    bool player = playback(o);
    if (!player && (o->kind != LINK || !playback(lookup(s, number(o, PW_KEY_LINK_OUTPUT_NODE))))) return true;
    o->probe = pw_registry_bind(s->registry, o->id, player ? PW_TYPE_INTERFACE_Node : PW_TYPE_INTERFACE_Link,
                                player ? PW_VERSION_NODE : PW_VERSION_LINK, sizeof(struct spa_hook));
    if (!o->probe) return false;
    struct spa_hook *hook = pw_proxy_get_user_data(o->probe);
    return player ? pw_node_add_listener((struct pw_node *)o->probe, hook, &node, o) >= 0 :
                    pw_link_add_listener((struct pw_link *)o->probe, hook, &link, o) >= 0;
}

static void added(void *data, uint32_t id, uint32_t permissions, const char *type,
                  uint32_t version, const struct spa_dict *props)
{
    struct session *s = data;
    if (props && PW_PERM_IS_R(permissions) && PW_PERM_IS_X(permissions))
        observe_output(&s->outputs, s->registry, id, type, version, props);
    if (spa_streq(type, PW_TYPE_INTERFACE_Profiler) && (permissions & PW_PROFILER_PERM_MASK) == PW_PROFILER_PERM_MASK)
        s->profiler = id;
    int kind = spa_streq(type, PW_TYPE_INTERFACE_Node) ? NODE :
               spa_streq(type, PW_TYPE_INTERFACE_Port) ? PORT :
               spa_streq(type, PW_TYPE_INTERFACE_Link) ? LINK : -1;
    if (kind < 0 || !props)
        return;
    struct object *o = calloc(1, sizeof *o);
    if (!o || !(o->props = pw_properties_new_dict(props))) {
        free(o);
        s->failed = true;
        return;
    }
    o->id = id;
    o->kind = kind;
    o->next = s->objects;
    s->objects = o;

    if (s->watching && !s->watch_owner && kind == NODE && spa_streq(prop(o, PW_KEY_NODE_NAME), SINK_NAME)) {
        static const struct pw_client_events events = {.version = PW_VERSION_CLIENT_EVENTS, .info = watch_state};
        s->client_id = number(o, PW_KEY_CLIENT_ID);
        s->watch_owner = pw_registry_bind(s->registry, s->client_id, PW_TYPE_INTERFACE_Client,
                                          PW_VERSION_CLIENT, 0);
        if (s->watch_owner) pw_client_add_listener(s->watch_owner, &s->client_hook, &events, s);
    }
    invalidate(s, o);
}

static void removed(void *data, uint32_t id)
{
    struct session *s = data;
    forget_output(&s->outputs, id);
    if (s->watching && s->watch_owner && id == s->client_id) {
        pw_proxy_destroy((struct pw_proxy *)s->watch_owner);
        s->watch_owner = NULL;
    }
    for (struct object **p = &s->objects; *p; p = &(*p)->next) {
        struct object *o = *p;
        if (o->id == id) {
            invalidate(s, o);
            *p = o->next;
            if (o->probe) pw_proxy_destroy(o->probe);
            pw_properties_free(o->props);
            free(o);
            break;
        }
    }
}

static void core_info(void *data, const struct pw_core_info *info)
{
    struct session *s = data;
    s->cookie = info->cookie;
}

static void done(void *data, uint32_t id, int seq)
{
    struct session *s = data;
    if (id == PW_ID_CORE && seq == s->seq)
        s->done = true;
}

static void error(void *data, uint32_t id, int seq, int res, const char *message)
{
    (void)id;
    (void)seq;
    (void)res;
    fprintf(stderr, "PipeWire: %s\n", message);
    ((struct session *)data)->failed = true;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static bool dispatch(struct session *s, int64_t end)
{
    int64_t left = end - now_ms();
    return !s->failed && left > 0 && pw_loop_iterate(s->loop, (int)left) >= 0 && !s->failed;
}

static bool sync_core(struct session *s)
{
    s->done = false;
    s->seq = pw_core_sync(s->core, PW_ID_CORE, 0);
    int64_t end = now_ms() + 2500;
    while (!s->done)
        if (s->seq < 0 || !dispatch(s, end))
            return false;
    return true;
}

static bool discover(struct session *s, struct pw_context *ctx)
{
    static const struct pw_core_events events = {
        .version = PW_VERSION_CORE_EVENTS, .info = core_info, .done = done, .error = error,
    };
    static const struct pw_registry_events globals = {
        .version = PW_VERSION_REGISTRY_EVENTS, .global = added, .global_remove = removed,
    };
    s->core = pw_context_connect(ctx, NULL, 0);
    if (!s->core || pw_core_add_listener(s->core, &s->core_hook, &events, s) < 0)
        return false;
    s->registry = pw_core_get_registry(s->core, PW_VERSION_REGISTRY, 0);
    if (!s->registry) return false;
    bool bound = s->apps ? applications_bind(s->apps, s->registry) :
                 pw_registry_add_listener(s->registry, &s->registry_hook, &globals, s) >= 0;
    if (!bound || !sync_core(s)) return false;
    /* Resolve link sources only after enumeration, then collect all bindings
     * in the same second round trip as the output observers. */
    if (s->streams)
        for (struct object *o = s->objects; o; o = o->next)
            if (!probe_stream(s, o)) return false;
    return sync_core(s);
}

static bool watch(struct session *s)
{
    /* Observe the reader too: a subscriber closing its pipe (even on a crash)
     * must release this client without waiting for another graph change. */
    struct pollfd fds[] = {{pw_loop_get_fd(s->loop), POLLIN, 0}, {STDOUT_FILENO, 0, 0}};
    if (fds[0].fd < 0 || puts("ready") < 0 || fflush(stdout))
        return false;
    s->outputs.changed = false;
    for (;;) {
        fds[1].events = s->outputs.changed ? POLLOUT : 0;
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))
            return true;
        if (fds[0].revents && (pw_loop_iterate(s->loop, 0) < 0 || s->failed))
            return false;
        if (fds[1].revents & POLLOUT) {
            if (puts("changed") < 0 || fflush(stdout))
                return false;
            s->outputs.changed = false;
        }
    }
}

static bool stereo(const struct session *s, const struct object *node)
{
    if (node->kind != NODE || !spa_streq(prop(node, PW_KEY_MEDIA_CLASS), "Audio/Sink") ||
        !prop(node, PW_KEY_NODE_NAME) || spa_streq(prop(node, PW_KEY_NODE_NAME), SINK_NAME) ||
        spa_streq(prop(node, PW_KEY_NODE_NAME), OUTPUT_NAME) || !serial(node))
        return false;
    unsigned left = 0, right = 0;
    for (struct object *p = s->objects; p; p = p->next) {
        if (p->kind != PORT || number(p, PW_KEY_NODE_ID) != node->id ||
            !spa_streq(prop(p, PW_KEY_PORT_DIRECTION), "in"))
            continue;
        const char *ch = prop(p, PW_KEY_AUDIO_CHANNEL);
        if (spa_streq(ch, "FL")) left++;
        else if (spa_streq(ch, "FR")) right++;
        else return false;
    }
    return left == 1 && right == 1;
}

/* Keep record boundaries intact even for malformed UTF-8. Skip blank labels. */
static bool print_text(const char *text, bool label)
{
    mbstate_t state = {0};
    bool visible = false;
    while (text && *text) {
        wchar_t c;
        size_t n = mbrtowc(&c, text, MB_CUR_MAX, &state);
        if (n == (size_t)-1 || n == (size_t)-2) {
            state = (mbstate_t){0};
            n = 1;
            c = ' ';
        }
        if (!iswprint(c))
            c = ' ';
        if (!label || visible || !iswspace(c)) {
            printf("%lc", (wint_t)c);
            visible = true;
        }
        text += n;
    }
    return visible;
}

static void description(const struct session *s, const struct object *o)
{
    const char *port = connector(&s->outputs, o->id);
    if (port && print_text(port, true))
        fputs(" · ", stdout);
    static const char *keys[] = {PW_KEY_NODE_DESCRIPTION, PW_KEY_NODE_NICK, PW_KEY_NODE_NAME};
    for (unsigned i = 0; i < SPA_N_ELEMENTS(keys); i++) {
        const char *label = prop(o, keys[i]);
        if (!print_text(label, true))
            continue;
        for (struct object *p = s->objects; p; p = p->next)
            if (p != o && p->kind == NODE && spa_streq(label, prop(p, keys[i])) && stereo(s, p)) {
                printf(" (%" PRIu64 ")", serial(o));
                break;
            }
        return;
    }
    printf("Output %" PRIu64, serial(o));
}

static bool destinations(struct session *s, const char *wanted, char *target)
{
    const char *name = default_sink(&s->outputs);
    unsigned defaults = 0, others = 0;
    uint32_t default_id = PW_ID_ANY;
    uint64_t preferred = 0, other = 0;
    for (struct object *o = s->objects; o; o = o->next) {
        if (!stereo(s, o))
            continue;
        char key[48];
        snprintf(key, sizeof key, "%u:%" PRIu64, s->cookie, serial(o));
        if (s->snapshot) {
            if (spa_streq(name, prop(o, PW_KEY_NODE_NAME))) {
                preferred = serial(o);
                default_id = o->id;
                defaults++;
            }
            if (s->destination_id && !s->running && o->id != s->destination_id &&
                output_state(&s->outputs, o->id) == PW_NODE_STATE_RUNNING) {
                other = serial(o);
                others++;
            }
            printf("output\t%s\t", key);
            description(s, o);
            putchar('\n');
        } else if (!wanted)
            printf("%s\t%s\n", key, prop(o, PW_KEY_NODE_NAME));
        else if (spa_streq(wanted, key)) {
            s->destination_id = o->id;
            snprintf(target, 32, "%" PRIu64, serial(o));
            return true;
        }
    }
    if (defaults == 1)
        printf("default_output\t%u:%" PRIu64 "\n", s->cookie, preferred);
    if (others == 1)
        printf("other_output\t%u:%" PRIu64 "\n", s->cookie, other);
    if (s->snapshot) {
        char output[OUTPUT_BYTES];
        output_key(&s->outputs, s->destination_id ? s->destination_id :
                   defaults == 1 ? default_id : PW_ID_ANY, output);
        print_preferences(output);
    }
    return !wanted;
}

/* Both endpoints must belong to one client. Keep the registry serial and
 * check it again on the bound proxy before any write, even if IDs recycle. */
static int route(struct session *s)
{
    struct object *sink = NULL, *out = NULL;
    for (struct object *o = s->objects; o; o = o->next) {
        if (o->kind != NODE)
            continue;
        const char *name = prop(o, PW_KEY_NODE_NAME);
        if (spa_streq(name, SINK_NAME)) {
            if (sink) return -1;
            sink = o;
        } else if (spa_streq(name, OUTPUT_NAME)) {
            if (out) return -1;
            out = o;
        }
    }
    if (!sink && !out)
        return 0;
    if (!sink || !out || !spa_streq(prop(sink, PW_KEY_MEDIA_CLASS), "Audio/Sink") ||
        !spa_streq(prop(out, PW_KEY_MEDIA_CLASS), "Stream/Output/Audio") ||
        number(sink, PW_KEY_CLIENT_ID) == PW_ID_ANY ||
        number(sink, PW_KEY_CLIENT_ID) != number(out, PW_KEY_CLIENT_ID))
        return -1;
    if (!serial(sink) || !serial(out) || (s->sink_id &&
        (s->serial != serial(sink) || s->output_serial != serial(out))))
        return -1;
    s->sink_id = sink->id;
    s->output_id = out->id;
    s->client_id = number(sink, PW_KEY_CLIENT_ID);
    s->serial = serial(sink);
    s->output_serial = serial(out);
    snprintf(s->base, sizeof s->base, "%u:%" PRIu64, s->cookie, s->serial);
    if (*s->follow)
        snprintf(s->route, sizeof s->route, "%s:%" PRIu64, s->base, s->generation);
    else
        strcpy(s->route, s->base);
    uint32_t target = 0;
    unsigned links = 0;
    for (struct object *o = s->objects; o; o = o->next) {
        if (o->kind != LINK || number(o, PW_KEY_LINK_OUTPUT_NODE) != out->id)
            continue;
        uint32_t id = number(o, PW_KEY_LINK_INPUT_NODE);
        if (target && id != target)
            return -1;
        target = id;
        links++;
    }
    s->destination_id = 0;
    if (!s->bound && !links) return 1;
    if (*s->follow && !spa_streq(s->follow, "ready")) {
        if (links && !spa_streq(s->follow, "linking")) return -1;
        for (struct object *o = s->objects; o; o = o->next)
            if (o->kind == NODE && serial(o) == s->target && stereo(s, o)) s->destination_id = o->id;
        return 1;
    }
    for (struct object *o = s->objects; o; o = o->next)
        if (o->id == target && links == 2 && stereo(s, o) && (!s->target || serial(o) == s->target)) {
            s->destination_id = target;
            return 1;
        }
    return -1;
}

static void owner_info(void *data, const struct pw_client_info *info)
{
    struct session *s = data;
    uint32_t uid, pid;
    if (!info->props || !spa_atou32(spa_dict_lookup(info->props, PW_KEY_SEC_UID), &uid, 10) ||
        uid != getuid() || !spa_atou32(spa_dict_lookup(info->props, PW_KEY_SEC_PID), &pid, 10) ||
        (s->pid && s->pid != pid)) {
        s->failed = true;
        return;
    }
    s->pid = pid;
    const char *protocol = spa_dict_lookup(info->props, ROUTE_PROTOCOL);
    if (!protocol || !*protocol || strlen(protocol) >= sizeof s->protocol ||
        protocol[strspn(protocol, "0123456789.")] || (*s->protocol && !spa_streq(protocol, s->protocol))) {
        s->failed = true;
        return;
    }
    strcpy(s->protocol, protocol);
    s->incompatible = !spa_streq(protocol, ENGINE_PROTOCOL);
    if (!s->incompatible && !spa_atou32(spa_dict_lookup(info->props, ROUTE_MODULES), &s->modules, 10))
        s->failed = true;
    const char *text = spa_dict_lookup(info->props, FOLLOW_STATE);
    if (text) {
        if (!s->incompatible && !spa_atou32(spa_dict_lookup(info->props, FOLLOW_HELPER), &s->helper_fd, 10))
            s->failed = true;
        uint64_t generation, target;
        const char *state = parse_follow_state(text, &generation, &target);
        if (!state) {
            s->failed = true;
            return;
        }
        if (*s->follow && (generation != s->generation || !spa_streq(state, s->follow))) s->stale = true;
        s->generation = generation;
        s->target = target;
        strcpy(s->follow, state);
    }
}

static void node_info(void *data, const struct pw_node_info *info)
{
    struct session *s = data;
    bool sink = info->id == s->sink_id;
    if (sink && (info->change_mask & PW_NODE_CHANGE_MASK_STATE)) {
        s->running = info->state == PW_NODE_STATE_RUNNING;
        if (!s->running && s->progress.sink) {
            s->progress.lost = true;
            s->pending = s->helper;
        }
    }
    if (sink && (info->change_mask & PW_NODE_CHANGE_MASK_PARAMS)) {
        for (uint32_t i = 0; i < info->n_params; i++) {
            const struct spa_param_info *p = &info->params[i];
            if (p->id != SPA_PARAM_Props)
                continue;
            /* Several slots can toggle the serial twice in one dispatch. */
            if ((s->props_flags ^ p->flags) & SPA_PARAM_INFO_SERIAL)
                s->changed = true;
            s->props_flags = p->flags;
        }
    }
    if (!(info->change_mask & PW_NODE_CHANGE_MASK_PROPS))
        return;
    uint32_t client;
    uint64_t serial;
    if (!info->props || !spa_atou32(spa_dict_lookup(info->props, PW_KEY_CLIENT_ID), &client, 10) ||
        client != s->client_id || !spa_streq(spa_dict_lookup(info->props, PW_KEY_NODE_NAME),
                                             sink ? SINK_NAME : OUTPUT_NAME) ||
        !spa_atou64(spa_dict_lookup(info->props, PW_KEY_OBJECT_SERIAL), &serial, 10) ||
        serial != (sink ? s->serial : s->output_serial))
        s->failed = true;
    else if (!sink) {
        const char *target = spa_dict_lookup(info->props, PW_KEY_TARGET_OBJECT);
        s->untargeted = !target && spa_streq(spa_dict_lookup(info->props, PW_KEY_NODE_AUTOCONNECT), "false");
        if (!s->untargeted && !spa_atou64(target, &s->target, 10)) s->failed = true;
    } else {
        const char *mode = spa_dict_lookup(info->props, ROUTE_MODE);
        s->mode = spa_streq(mode, "explicit") ? "explicit" :
                  spa_streq(mode, "device") ? "device" : spa_streq(mode, "follow") ? "follow" : "unknown";
        s->bound = true;
    }
}

static void parameter(void *data, int seq, uint32_t id, uint32_t index, uint32_t next,
                      const struct spa_pod *param)
{
    struct session *s = data;
    (void)seq;
    (void)index;
    (void)next;
    if (!param)
        return;
    if (id == SPA_PARAM_Format) {
        const struct spa_pod_prop *rate = spa_pod_find_prop(param, NULL, SPA_FORMAT_AUDIO_rate);
        if (rate)
            spa_pod_get_int(&rate->value, &s->rate);
        return;
    }
    if (id != SPA_PARAM_Props || !s->expected)
        return;
    const struct spa_pod_prop *params = spa_pod_find_prop(param, NULL, SPA_PROP_params);
    if (!params)
        return;
    struct spa_pod_parser parser;
    struct spa_pod_frame frame;
    spa_pod_parser_pod(&parser, &params->value);
    if (spa_pod_parser_push_struct(&parser, &frame) < 0)
        return;
    const char *key;
    struct spa_pod *value;
    unsigned mult = 0, add = 0;
    bool bass = false, left = false, right = false;
    while (spa_pod_parser_get_string(&parser, &key) == 0 &&
           spa_pod_parser_get_pod(&parser, &value) == 0) {
        bool locked;
        /* The remote node indexes all parameter types together. Identify
         * adapter Props by their contents, not by a presumed index zero. */
        if (spa_streq(key, "audioconvert.filter-graph.disable") && spa_pod_get_bool(value, &locked) == 0) {
            s->unlocked = !locked;
            return;
        }
        /* LADSPA_HINT_INTEGER is exposed as a SPA Int, not a Float. */
        int32_t db;
        if (spa_streq(key, BASS_BOOST)) {
            if (!s->expected->bass_db || spa_pod_get_int(value, &db) < 0 || db != s->expected->bass_db) {
                s->unknown = true;
                return;
            }
            bass = true;
            continue;
        }
        float v;
        if (spa_streq(key, WARMTH_LEFT) || spa_streq(key, WARMTH_RIGHT)) {
            if (!s->expected->warmth_mix || spa_pod_get_float(value, &v) < 0 || v != s->expected->warmth_mix) {
                s->unknown = true;
                return;
            }
            if (spa_streq(key, WARMTH_LEFT)) left = true;
            else right = true;
            continue;
        }
        if (spa_pod_get_float(value, &v) < 0)
            continue;
        /* Both halves of the power threshold must match in the same graph. */
        if (s->expected->mult[COMPRESSION] && v == s->expected->mult[COMPRESSION]) {
            if (spa_streq(key, "floor:Min")) add |= 1u << COMPRESSION;
            if (spa_streq(key, "ratio:Mult")) mult |= 1u << COMPRESSION;
        }
        for (unsigned i = 0; i < GRAPH_SLOTS; i++) {
            const char *tag = s->expected->marker[i];
            size_t len = strlen(tag);
            if (!len || strncmp(key, tag, len))
                continue;
            if (i == LIMITER) {
                if (spa_streq(key + len, ":Ceiling") && v == s->expected->mult[i]) {
                    mult |= 1u << i;
                    add |= 1u << i;
                }
                continue;
            }
            if (spa_streq(key + len, ":Add") && v == s->expected->add[i])
                add |= 1u << i;
            if (spa_streq(key + len, ":Mult") && v == s->expected->mult[i])
                mult |= 1u << i;
        }
    }
    /* A shared graph is confirmed only with exactly the selected controls. */
    if ((bass || left || right) && bass == !!s->expected->bass_db &&
        left == right && left == !!s->expected->warmth_mix) {
        mult |= 1u << BASS;
        add |= 1u << BASS;
    }
    if (!mult || mult != add || (s->observed & mult))
        s->unknown = true;
    s->observed |= mult & add;
}

/* Stable across protocol bumps. The record corroborates an already verified
 * PipeWire peer; it never supplies a PID, route or filename to act on. */
#define OWNER "owner"
static bool launch_record(const struct session *s, const struct stat *image, bool create)
{
    if (s->lock < 0) return false;
    char path[64], line[1024], text[256];
    snprintf(path, sizeof path, "/proc/%u/stat", s->pid);
    FILE *file = fopen(path, "re");
    if (!file) return false;
    /* The comm field can contain spaces and parentheses. Field 22 is the
     * process start time in clock ticks since boot. */
    char *fields = fgets(line, sizeof line, file) ? strrchr(line, ')') : NULL;
    fclose(file);
    if (!fields || fields[1] != ' ') return false;
    fields += 2;
    for (int i = 3; i < 22; i++) if (!strsep(&fields, " ")) return false;
    uint64_t ticks;
    if (!spa_atou64(strsep(&fields, " "), &ticks, 10) || !ticks) return false;
    int n = snprintf(text, sizeof text, "owner1 %s %" PRIu64 " %u %" PRIu64 " %ju %ju %s\n",
                     s->base, s->output_serial, s->pid, ticks, (uintmax_t)image->st_dev,
                     (uintmax_t)image->st_ino, s->protocol);
    if (n < 0 || (size_t)n >= sizeof text) return false;
    if (create) return publish_private(s->lock, OWNER, text, 0);
    char saved[CONFIG_BYTES];
    return read_private_text(s->lock, OWNER, saved) && spa_streq(saved, text);
}

static bool same_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static bool verified_image(struct session *s, bool launching)
{
    char path[64];
    struct stat local, live;
    if (s->helper || (launching && *s->follow)) {
        /* A Follow launch must pin its own controller, not a replacement
         * racing startup. Check that same descriptor on each --switch. */
        snprintf(path, sizeof path, "/proc/%u/fd/%u", s->pid, s->helper_fd);
        if ((s->helper && s->pid != (uint32_t)getppid()) || s->incompatible || stat(path, &local) ||
            stat("/proc/self/exe", &live) || !same_file(&local, &live)) return false;
    }
    snprintf(path, sizeof path, "/proc/%u/exe", s->pid);
    if (stat(path, &live)) return false;
    bool installed = lstat(s->host, &local) == 0;
    if (installed && same_file(&local, &live))
        return !launching || (!s->incompatible && launch_record(s, &live, true));
    if (launching || live.st_nlink) return false;
    if (installed) {
        if (!S_ISREG(local.st_mode) || local.st_dev != live.st_dev || local.st_uid != live.st_uid) return false;
    } else if (!s->helper || errno != ENOENT) return false;
    char original[PATH_MAX + 16];
    ssize_t n = readlink(path, original, sizeof original);
    size_t len = strlen(s->host);
    if (n != (ssize_t)(len + strlen(" (deleted)")) || memcmp(original, s->host, len) ||
        memcmp(original + len, " (deleted)", strlen(" (deleted)")) || !launch_record(s, &live, false))
        return false;
    s->updated = true;
    return true;
}

static bool attach(struct session *s, pid_t child)
{
    static const struct pw_client_events client_events = {
        .version = PW_VERSION_CLIENT_EVENTS, .info = owner_info,
    };
    static const struct pw_node_events node_events = {
        .version = PW_VERSION_NODE_EVENTS, .info = node_info, .param = parameter,
    };
    struct pw_client *client = pw_registry_bind(s->registry, s->client_id,
                                               PW_TYPE_INTERFACE_Client, PW_VERSION_CLIENT, 0);
    s->sink = pw_registry_bind(s->registry, s->sink_id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0);
    struct pw_node *out = pw_registry_bind(s->registry, s->output_id,
                                          PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0);
    if (!client || !s->sink || !out ||
        pw_client_add_listener(client, &s->client_hook, &client_events, s) < 0 ||
        pw_node_add_listener(s->sink, &s->sink_hook, &node_events, s) < 0 ||
        pw_node_add_listener(out, &s->output_hook, &node_events, s) < 0 ||
        !sync_core(s) || !s->bound || s->pid <= 1 || s->untargeted != !!*s->follow ||
        !!*s->follow != spa_streq(s->mode, "follow") || (!*s->follow && !s->target) || route(s) != 1)
        return false;
    /* Never signal a PID found by name. Pin the server-reported peer before
     * comparing its executable with the controller's sibling host. */
    s->pidfd = pidfd_open(s->pid, 0);
    return s->pidfd >= 0 && sync_core(s) && route(s) == 1 && (!child || s->pid == (uint32_t)child) &&
           verified_image(s, child != 0) && poll(&(struct pollfd){s->pidfd, POLLIN, 0}, 1, 0) == 0;
}

static bool readback(struct session *s, const struct graphs *graphs)
{
    static const struct pw_node_events format_events = {
        .version = PW_VERSION_NODE_EVENTS, .param = parameter,
    };
    s->rate = 0;
    /* Rate-following loopback streams can omit rate. Read the linked sink. */
    if (s->running && s->destination_id && (!*s->follow || spa_streq(s->follow, "ready"))) {
        if (!s->destination) {
            s->destination = pw_registry_bind(s->registry, s->destination_id,
                                              PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0);
            if (!s->destination || pw_node_add_listener(s->destination, &s->destination_hook,
                                                        &format_events, s) < 0)
                return false;
        }
        if (pw_node_enum_params(s->destination, 0, SPA_PARAM_Format, 0, 1, NULL) < 0)
            return false;
    }
    s->observed = 0;
    s->unknown = s->unlocked = false;
    s->expected = graphs;
    bool ok = (!graphs || pw_node_enum_params(s->sink, 0, SPA_PARAM_Props, 0, UINT32_MAX, NULL) >= 0) &&
              sync_core(s) && route(s) == 1;
    s->expected = NULL;
    return ok;
}

static bool supported_rate(const struct session *s);
static bool apply(struct session *s, const struct graphs *g, unsigned changed);

/* A connector can change and return within one dispatch, without replacing
 * the sink or links. Check each published map, not just the last one. */
static void check_pin(struct outputs *outputs)
{
    struct session *s = SPA_CONTAINER_OF(outputs, struct session, outputs);
    char key[OUTPUT_BYTES];
    output_key(outputs, s->pinned_id, key);
    if (!spa_streq(key, s->pinned_key)) s->stale = true;
}

static void pin_fixed_output(struct session *s, const struct chain *c)
{
    if (*s->follow) return; /* The owner publishes binding generations. */
    s->pinned_id = s->destination_id;
    strcpy(s->pinned_key, c->output);
    s->outputs.notify = check_pin;
}

static bool same_output(const struct session *s, const struct chain *c)
{
    char output[OUTPUT_BYTES];
    if (s->stale) return false;
    if (*s->follow) {
        uint64_t serial;
        if (!s->destination_id || !*c->output ||
            effective_sink(&s->outputs, &serial) != s->destination_id || serial != s->target)
            return false;
    }
    output_key(&s->outputs, s->destination_id, output);
    return spa_streq(output, c->output);
}

/* New requests still preflight the installation. A Follow handoff uses the
 * original engine's retained modules even while the package is absent. */
static unsigned installed_modules(const struct chain *c, unsigned stages)
{
    /* Warmth alone uses the Bass slot, but no plugin. */
    unsigned wanted = stages & c->enabled;
    char path[PATH_MAX];
    if ((wanted & (1u << LIMITER)) && !module_path(path, sizeof path, "sample-limiter.so"))
        wanted &= ~(1u << LIMITER);
    if ((wanted & (1u << BASS)) && !module_path(path, sizeof path, "dynamic-bass.so"))
        wanted &= ~(1u << BASS);
    return wanted;
}

static bool start_host(struct session *s, const char *mode, const char *target, const struct chain *c)
{
    unsigned wanted = active_stages(c);
    struct graphs g;
    if (!build_graphs(c, &g, wanted, installed_modules(c, wanted)))
        return false;
    char cookie[16], trim[32], preamp[32], channels[16], mix[16], ceiling[16] = "", bass[16] = "";
    char compression[16] = "", graphic_db[32], warmth[16] = "";
    if (wanted & (1u << COMPRESSION)) snprintf(compression, sizeof compression, "%d", c->compression_db);
    if (g.bass_db) snprintf(bass, sizeof bass, "%d", g.bass_db);
    if (g.warmth_mix) snprintf(warmth, sizeof warmth, "%d", c->warmth_db);
    if (wanted & (1u << LIMITER)) snprintf(ceiling, sizeof ceiling, "%.1f", c->limiter_db);
    snprintf(mix, sizeof mix, "%u", g.ir_channels ? c->ir_mix : 0);
    snprintf(channels, sizeof channels, "%u", g.ir_channels);
    snprintf(cookie, sizeof cookie, "%u", s->cookie);
    snprintf(trim, sizeof trim, "%.9g", wanted & (1u << TRIM) ? c->trim : 0);
    bool param = !c->bypass && (c->enabled & (1u << EQ)), graphic = !c->bypass && c->graphic_enabled;
    snprintf(preamp, sizeof preamp, "%.9g", param ? c->preamp_db : 0);
    snprintf(graphic_db, sizeof graphic_db, "%.9g", graphic ? graphic_preamp(c) : 0);
    pid_t child = fork();
    if (child < 0)
        return false;
    if (!child) {
        /* Don't keep the calling terminal or a controller's capture pipes alive. */
        if (setsid() < 0 || close_range(0, ~0u, 0) < 0 || open("/dev/null", O_RDWR) != 0 ||
            dup2(0, 1) < 0 || dup2(0, 2) < 0)
            _exit(126);
        execl(s->host, s->host, mode, cookie, target, wanted ? trim : NULL, preamp,
              param ? c->bands : "", wanted & (1u << IR) ? c->impulse : "", channels,
              wanted & (1u << STEREO) ? c->stereo : "", mix,
              wanted & (1u << CROSSFEED) ? crossfeed_name(c->crossfeed) : "", ceiling, bass, compression,
              graphic_db, graphic ? selected_graphic(c) : "", warmth, (char *)NULL);
        _exit(127);
    }
    bool recorded = false;
    int64_t end = now_ms() + 6000;
    while (route(s) != 1 || (target && !s->destination_id)) {
        if (waitpid(child, NULL, WNOHANG) != 0)
            return false;
        if (!dispatch(s, end))
            goto failed;
    }
    if (!attach(s, child))
        goto failed;
    recorded = true;
    if (!target && !*s->follow) goto failed;
    if (wanted) {
        if (!readback(s, &g) || !s->unlocked)
            goto failed;
        /* A suspended adapter cannot confirm its controls until playback. */
        if (s->running && (!supported_rate(s) || !apply(s, &g, 0) || !s->unlocked))
            goto failed;
        if (s->running && (s->unknown || s->observed != wanted || !supported_rate(s)))
            goto failed;
    }
    if ((target && !same_output(s, c)) || !discard_chain(CANDIDATE, NULL, c->impulse) ||
        !discard_chain(SELECTION, NULL, c->impulse))
        goto failed;
    if (target) {
        if (!save_chain(SELECTION, s->route, c)) goto failed;
        remember(mode + 2, NULL);
    }
    if (s->notify_fd >= 0) {
        if (write(s->notify_fd, &s->pid, sizeof s->pid) != sizeof s->pid) goto failed;
    } else
        printf("%s\n", target ? s->route : s->base);
    return true;
failed:
    /* This is still our unreaped child, never an arbitrary registry PID. */
    kill(child, SIGKILL);
    waitpid(child, NULL, WNOHANG);
    if (recorded) unlink(OWNER);
    return false;
}

static bool activate(struct session *s, const char *mode, const char *key, bool resume)
{
    char target[32];
    if ((!spa_streq(mode, "--explicit") && !spa_streq(mode, "--device")) ||
        route(s) != 0 || !destinations(s, key, target))
        return false;
    struct chain c = {0};
    output_key(&s->outputs, s->destination_id, c.output);
    if (!*c.output) {
        fputs(resume ? "tonewoodctl: cannot uniquely identify this output; activate without effects instead\n" :
              "tonewoodctl: output not identified; settings will not be remembered\n", stderr);
        if (resume) return false;
    }
    if (resume && checkpoint_status(c.output) != 0 && !load_preset(NULL, &c)) {
        fputs("tonewoodctl: cannot restore last settings; check the checkpoint and impulse or activate without effects\n", stderr);
        return false;
    }
    pin_fixed_output(s, &c);
    if (start_host(s, mode, target, &c))
        return true;
    if (*c.impulse) unlink(c.impulse);
    return false;
}

static bool unfinished(void)
{
    return lstat(CANDIDATE, &(struct stat){0}) == 0 || errno != ENOENT;
}

static bool deactivate(struct session *s)
{
    if (pidfd_send_signal(s->pidfd, SIGTERM, NULL, 0) < 0)
        return false;
    int64_t end = now_ms() + 3000;
    while (route(s) != 0)
        if (!dispatch(s, end))
            return false;
    if (poll(&(struct pollfd){s->pidfd, POLLIN, 0}, 1, SPA_MAX(0, end - now_ms())) != 1)
        return false;

    bool removed = unlink(OWNER) == 0 || errno == ENOENT;
    const char *route = *s->follow ? NULL : s->route;
    bool retired = discard_chain(CANDIDATE, route, NULL);
    return discard_chain(SELECTION, route, NULL) && retired && removed;
}

static bool supported_rate(const struct session *s)
{
    return s->rate == 44100 || s->rate == 48000;
}

static bool apply_batch(struct session *s, const struct graphs *g, unsigned changed)
{
    s->changed = false;
    if (s->stale || !s->unlocked || submit(s->sink, g, changed) < 0)
        return false;
    /* A core sync alone acknowledges the server, not the remote adapter. */
    int64_t end = now_ms() + 2500;
    while (!s->changed)
        if (!dispatch(s, end))
            return false;
    return readback(s, g) && !s->stale;
}

static bool apply(struct session *s, const struct graphs *g, unsigned changed)
{
    /* PipeWire 1.6.12 has one spare handle at capacity. An install keeps it
     * until the Props update completes; clears borrow it and can share a batch. */
    _Static_assert(GRAPH_SLOTS <= 8, "revisit PipeWire graph update capacity");
    unsigned installs = 0;
    for (unsigned i = 0; i < GRAPH_SLOTS; i++)
        if ((changed & (1u << i)) && *g->text[i]) installs |= 1u << i;
    if (!installs || !(changed & (changed - 1))) /* Refresh, clear-only or single edit. */
        return apply_batch(s, g, changed);

    /* Protect first, clear obsolete effects before adding new ones, and
     * retire protection last. Recovery cannot trust slots not yet updated. */
    unsigned clears = changed & ~installs, done = 0;
    unsigned groups[] = { installs & PROTECTION, clears & ~PROTECTION, installs & ~PROTECTION, clears & PROTECTION };
    for (unsigned i = 0; i < SPA_N_ELEMENTS(groups); i++) {
        unsigned left = groups[i];
        while (left) {
            unsigned batch = (left & installs) ? left & -left : left;
            done |= batch;
            bool idle_handoff = s->helper && !s->running;
            if (!apply_batch(s, g, batch) || !s->unlocked)
                return false;
            /* RUNNING can arrive in the same dispatch as an idle Props reply.
             * Refresh missing controls while detached; never replay the install. */
            if (idle_handoff && s->running && (installs & done & ~s->observed) &&
                (!apply_batch(s, g, 0) || !s->unlocked || !s->running))
                return false;
            if (s->running && (s->observed & done) != (installs & done))
                return false;
            left &= ~batch;
        }
    }
    return true;
}

static bool wait_frames(struct session *s, unsigned count)
{
    int64_t end = now_ms() + 2500;
    while (s->progress.frames < count)
        if (s->progress.lost || s->stale || !dispatch(s, end))
            return false;
    return !s->progress.lost && !s->stale && s->running && route(s) == 1;
}

static unsigned changed_settings(const struct chain *a, const struct chain *b)
{
    unsigned change = 0;
    if (a->trim != b->trim) change |= 1u << TRIM;
    if (((a->enabled ^ b->enabled) & (1u << EQ)) || a->graphic_enabled != b->graphic_enabled ||
        a->preamp_db != b->preamp_db || !spa_streq(a->bands, b->bands) ||
        a->curve != b->curve || a->graphic_preamp_db != b->graphic_preamp_db ||
        !spa_streq(a->graphic_bands, b->graphic_bands))
        change |= 1u << EQ;
    if (!spa_streq(a->impulse, b->impulse) || a->ir_mix != b->ir_mix) change |= 1u << IR;
    if (!spa_streq(a->stereo, b->stereo)) change |= 1u << STEREO;
    if (a->crossfeed != b->crossfeed) change |= 1u << CROSSFEED;
    if (selected_ceiling(a) != selected_ceiling(b)) change |= 1u << LIMITER;
    if (((a->enabled ^ b->enabled) & (1u << BASS)) || a->bass_db != b->bass_db ||
        a->warmth_enabled != b->warmth_enabled || a->warmth_db != b->warmth_db) change |= 1u << BASS;
    if (a->compression_db != b->compression_db) change |= 1u << COMPRESSION;
    return change;
}

/* Never promote an interrupted ramp or use its requested level on resume. */
static bool interrupted_trim(const char *route, const struct chain *c)
{
    struct chain next;
    return !c->bypass && load_chain(CANDIDATE, route, &next) && !next.bypass && next.trim > 0 &&
           spa_streq(c->output, next.output) && spa_streq(c->preset, next.preset) &&
           spa_streq(c->impulse_name, next.impulse_name) && c->limiter_set == next.limiter_set &&
           c->warmth_set == next.warmth_set &&
           ((c->enabled ^ next.enabled) | changed_settings(c, &next)) == (1u << TRIM);
}

/* Only the verified host can request a detached handoff. A pending selection
 * may have been edited since the initial switch; re-read it on first play. */
static bool handoff(struct session *s)
{
    struct chain c = {0};
    bool install = spa_streq(s->follow, "switching");
    if (s->pid != (uint32_t)getppid() || s->stale || !s->destination_id) return false;
    bool interrupted = unfinished();
    if (install) {
        output_key(&s->outputs, s->destination_id, c.output);
        if (!*c.output || (checkpoint_status(c.output) && !load_preset(NULL, &c))) return false;
    } else if (!spa_streq(s->follow, "verifying") || !load_chain(SELECTION, s->route, &c) ||
               (interrupted && !interrupted_trim(s->route, &c)))
        return false;
    struct graphs g;
    if (!build_graphs(&c, &g, ALL_SLOTS, s->modules) || !readback(s, &g) || !same_output(s, &c) || !s->unlocked) {
        if (install && *c.impulse) unlink(c.impulse);
        return false;
    }
    struct chain old = {0};
    if (install) {
        if (!load_chain(SELECTION, NULL, &old))
            *old.impulse = 0;
        if (interrupted) {
            /* Either file may still own the live IR after an interrupted edit.
             * Retire the uncertain graph while detached, before reusing its slot. */
            struct graphs dry = {0};
            if (!apply(s, &dry, ALL_SLOTS) || !s->unlocked || !same_output(s, &c) ||
                (s->running && (!apply(s, &dry, 0) || s->unknown || s->observed)) ||
                !discard_chain(CANDIDATE, NULL, old.impulse)) {
                if (*c.impulse) unlink(c.impulse);
                return false;
            }
        }
        if (!save_chain(CANDIDATE, s->route, &c)) {
            if (*c.impulse) unlink(c.impulse);
            return false;
        }
        if (!apply(s, &g, ALL_SLOTS) || !s->unlocked || !same_output(s, &c)) return false;
    }
    /* Only a detached same-binding resume can replace an unfinished gain
     * ramp. Its Props update doubles as the normal full control refresh. */
    bool recover_trim = !install && interrupted;
    if (s->running) {
        s->progress.sink = s->sink_id;
        if (!apply(s, &g, recover_trim ? 1u << TRIM : 0) || !s->unlocked) return false;
        if (!s->pending) {
            if (s->unknown || s->observed != active_stages(&c) ||
                !watch_cycles(&s->progress, s->core, s->registry, s->profiler)) return false;
            bool progressed = wait_frames(s, 1);
            s->rate = s->progress.rate;
            if (!s->pending && (!progressed || !supported_rate(s))) return false;
        }
    } else s->pending = true;
    if (!same_output(s, &c)) return false;
    if (recover_trim && !s->pending && unlink(CANDIDATE) < 0) return false;
    if (install) {
        if (rename(CANDIDATE, SELECTION) < 0) return false;
        if (*old.impulse && !spa_streq(old.impulse, c.impulse)) unlink(old.impulse);
    }
    return true;
}

static bool editable(const struct session *s)
{
    return !*s->follow || spa_streq(s->follow, "ready") || (spa_streq(s->follow, "pending") && !s->running);
}

static float gain(const struct chain *c)
{
    return c->enabled & (1u << TRIM) ? c->trim : 1.0f;
}

static void checkpoint(const struct chain *c)
{
    if (*c->output && !save_preset(NULL, c))
        fputs("tonewoodctl: could not save last settings for this output\n", stderr);
}

static bool preset_edit(struct session *s, const char *command, const char *name, const char *to,
                        const char *expected)
{
    struct chain c;
    if (unfinished() || !load_chain(SELECTION, s->route, &c) || !same_output(s, &c))
        return false;
    if (expected && !spa_streq(c.preset, expected)) {
        fputs("tonewoodctl: current preset changed; check the selection before trying again\n", stderr);
        return false;
    }
    if (spa_streq(command, "save") || spa_streq(command, "replace")) {
        if (!(spa_streq(command, "save") ? save_preset(name, &c) : replace_preset(name, &c))) {
            fputs("tonewoodctl: cannot save preset; check the name and impulse\n", stderr);
            return false;
        }
        to = name;
    } else {
        if (!(to ? rename_preset(name, to) : delete_preset(name)))
            return false;
        if (!spa_streq(c.preset, name))
            return true;
    }
    strcpy(c.preset, to ? to : "");
    remember(NULL, c.preset);
    if (!save_chain(SELECTION, s->route, &c))
        fputs("tonewoodctl: preset changed but could not update its current name\n", stderr);
    else
        checkpoint(&c);
    return true;
}

/* A new selection's markers cannot tell us which protections are live. */
static bool refresh_current(struct session *s, const struct chain *old, struct graphs *prior)
{
    int32_t rate = s->rate;
    return build_graphs(old, prior, 0, 0) && apply(s, prior, 0) && s->running && s->unlocked &&
           !s->unknown && s->observed == active_stages(old) && s->rate == rate && !s->progress.lost &&
           same_output(s, old);
}

static bool control(struct session *s, const char *command, const char *value)
{
    struct chain old = {0};
    if (!load_chain(SELECTION, s->route, &old) || !same_output(s, &old)) {
        fprintf(stderr, "tonewoodctl: route %s has no matching selection; deactivate to recover\n", s->route);
        return false;
    }
    pin_fixed_output(s, &old);
    struct chain c = old;
    bool status = !value && spa_streq(command, "status");
    bool verify = !value && spa_streq(command, "verify");
    bool edit = !status && !verify;
    bool unresolved = unfinished();
    bool whole = value ? spa_streq(command, "load") : spa_streq(command, "recall");
    bool master = edit && !value && !whole;
    if (unresolved && (value || whole)) {
        fputs("tonewoodctl: incomplete update; bypass or restore before editing\n", stderr);
        return false;
    }

    if (whole) {
        if (!load_preset(value, &c)) {
            fputs(value ? "tonewoodctl: cannot load preset; check the name and impulse\n" :
                  "tonewoodctl: need a fresh route and valid last settings to recall\n", stderr);
            return false;
        }
    } else if (edit && !edit_chain(&c, command, value)) {
        s->import_error = value && spa_streq(command, "autoeq");
        if (!s->import_error) fprintf(stderr, "tonewoodctl: invalid %s command or input\n", command);
        return false;
    }
    struct graphs g;
    bool new_ir = !spa_streq(old.impulse, c.impulse);
    unsigned change = 0, wanted = active_stages(&c);
    if (master || (whole && !old.bypass)) {
        /* Explicit bypass/restore also recovers from external slot loss. */
        change = ALL_SLOTS;
    } else if (edit && !c.bypass) {
        change = (wanted ^ active_stages(&old)) | changed_settings(&old, &c);
    }
    if (!build_graphs(&c, &g, change, s->modules & installed_modules(&c, change & wanted))) {
        fputs("tonewoodctl: invalid effect settings or unavailable impulse\n", stderr);
        goto rejected;
    }
    if (!readback(s, &g) || !same_output(s, &c))
        goto rejected;
    if (master && s->running) {
        /* Opposing gains can expose a louder intermediate chain in either
         * direction. Refuse before staging, including on explicit reapply. */
        int guard = bypass_guard();
        unsigned effects = (active_stages(&old) | wanted) & ~PROTECTION;
        if (guard < 0) {
            fputs("tonewoodctl: cannot read the bypass guard setting; pause playback first\n", stderr);
            goto rejected;
        }
        if (guard && stdc_count_ones(effects) > 1) {
            fputs("tonewoodctl: pause playback before bypassing or restoring multiple effects\n", stderr);
            goto rejected;
        }
        struct graphs prior;
        if (guard && (unresolved || !refresh_current(s, &old, &prior))) {
            fputs("tonewoodctl: current processing not confirmed; pause playback before recovery\n", stderr);
            goto rejected;
        }
    }
    if (whole && s->running && !old.bypass) {
        fputs("tonewoodctl: pause playback or bypass before recalling a whole chain\n", stderr);
        goto rejected;
    }
    if (s->running && (change & wanted) && !supported_rate(s)) {
        fprintf(stderr, "tonewoodctl: unsupported or unknown destination rate (%d Hz)\n", s->rate);
        goto rejected;
    }
    bool processing = wanted & ((1u << EQ) | (1u << IR) | (1u << CROSSFEED) | (1u << BASS));
    if (change && processing && gain(&c) == 1)
        fputs("tonewoodctl: note: effects without independent attenuation; check headroom before playback\n", stderr);
    if (change && g.width > 100 && gain(&c) * g.width > 100)
        fprintf(stderr, "tonewoodctl: note: stereo widening can multiply peaks by %.2f; check input headroom\n",
                g.width / 100.0);
    bool fade = s->running && change == (1u << TRIM) && gain(&old) != gain(&c);
    if (fade) {
        s->progress.sink = s->sink_id;
        s->progress.rate = s->rate;
        if (!supported_rate(s) || !watch_cycles(&s->progress, s->core, s->registry, s->profiler) ||
            !wait_frames(s, 1)) {
            fputs("tonewoodctl: no verified audio progress; pause before editing trim\n", stderr);
            goto rejected;
        }
    }
    bool fresh = change || (verify && s->running);
    /* Stage master switches too. A recovery must not overwrite an earlier
     * candidate that may still own the live IR. */
    bool stage = change && !unresolved;
    if (fresh) {
        if (!s->unlocked || (stage && !save_chain(CANDIDATE, s->route, &c)))
            goto rejected;
        /* Do not change one live slot on the assumption that another still
         * provides attenuation. */
        if (change && value && s->running) {
            struct graphs prior;
            if (!refresh_current(s, &old, &prior)) {
                puts("headroom=unverified check=mismatch recovery=required");
                goto uncertain;
            }
            g.adjust_compression = change == (1u << COMPRESSION) && (wanted & s->observed & change);
            if (change == (1u << BASS)) {
                g.adjust_warmth = prior.warmth_mix && g.warmth_mix && prior.bass_db == g.bass_db;
                g.adjust_bass = prior.bass_db && g.bass_db && prior.warmth_mix == g.warmth_mix;
            }
        }
        if (fade) {
            struct graphs ramp = g;
            if (!make_ramp(&ramp, gain(&old), gain(&c)) || !apply(s, &ramp, change) ||
                !s->running || !s->unlocked || s->rate != (int32_t)s->progress.rate ||
                s->unknown || s->observed != (active_stages(&old) | (1u << TRIM))) {
                fprintf(stderr, "tonewoodctl: ramp not confirmed (observed=%u unknown=%u)\n", s->observed, s->unknown);
                goto uncertain;
            }
            reset_progress(&s->progress);
            if (!wait_frames(s, s->progress.rate / 50 + 1)) {
                fputs("tonewoodctl: lost audio progress during trim transition\n", stderr);
                goto uncertain;
            }
        }
        if (!apply(s, &g, change) || (fade && (s->progress.lost || !s->running ||
            s->rate != (int32_t)s->progress.rate)))
            goto uncertain;
    }
    bool matches = s->unlocked && !s->unknown && s->observed == wanted &&
                   (!wanted || supported_rate(s));
    const char *check = !s->running ? "pending" : !fresh ? "cached" : matches ? "matched" : "mismatch";
    const char *headroom = !s->running || !fresh || !matches || (unresolved && !edit) ? "unverified" :
                           processing || g.width > 100 ? "review" : "unity-or-less";
    printf("%s target=%u:%" PRIu64 " target_rate=%d bypass=%s trim=%s eq=%s ir=%s stereo=%s crossfeed=%s "
           "limiter=%s limiter_db=%.1f bass=%s bass_db=%u compression=%s compression_db=%d "
           "warmth=%s warmth_db=%d trim_scale=%.9g preamp_db=%.9g graphic=%s graphic_preamp_db=%.9g ir_mix=%u "
           "headroom=%s observed=%u unknown=%u check=%s%s\n",
           s->route, s->cookie, s->target, s->rate, c.bypass ? "on" : "off",
           c.enabled & (1u << TRIM) ? "on" : "off", c.enabled & (1u << EQ) ? "on" : "off",
           c.enabled & (1u << IR) ? "on" : "off", c.enabled & (1u << STEREO) ? "on" : "off",
           c.enabled & (1u << CROSSFEED) ? crossfeed_name(c.crossfeed) : "off",
           c.enabled & (1u << LIMITER) ? "on" : "off", selected_ceiling(&c),
           c.enabled & (1u << BASS) ? "on" : "off", selected_bass(&c),
           c.enabled & (1u << COMPRESSION) ? "on" : "off", selected_compression(&c),
           c.warmth_enabled ? "on" : "off", selected_warmth(&c), c.trim, c.preamp_db,
           c.graphic_enabled ? "on" : "off", graphic_preamp(&c), c.ir_mix, headroom, s->observed, s->unknown, check,
           unresolved && !edit ? " recovery=required" : "");
    if (verify && !s->running)
        fputs("tonewoodctl: route idle; start playback through this route to verify controls\n", stderr);
    if (!edit)
        return status || (fresh && s->running && matches && !unresolved);
    if ((fresh && s->running && !matches) || !same_output(s, &c) ||
        (stage ? rename(CANDIDATE, SELECTION) < 0 : !save_chain(SELECTION, s->route, &c)))
        goto uncertain;
    if (unresolved && !discard_chain(CANDIDATE, s->route, c.impulse))
        return false;
    if (new_ir && *old.impulse)
        unlink(old.impulse);
    checkpoint(&c);
    if (whole && value)
        remember(NULL, value);
    return true;
uncertain:
    /* Without a graph change no staged or live slot can own the new IR. */
    if (edit && !change) {
        fputs("tonewoodctl: could not publish selection\n", stderr);
        goto rejected;
    }
    fputs("tonewoodctl: live state not confirmed; stop playback before bypass, restore or deactivation\n", stderr);
    return false;
rejected:
    if (new_ir && *c.impulse) unlink(c.impulse);
    return false;
}

/* Each source is visited once, after the final dispatch. Mark covered output
 * ports, not just links: fan-out on one channel cannot account for another. */
static const struct object *stream_target(const struct session *s, const struct object *src,
                                          bool onward, bool *mixed)
{
    if (!src || !src->active || !src->ports) return NULL;
    const struct object *target = NULL;
    unsigned covered = 0, stereo = 0;
    for (struct object *l = s->objects; l; l = l->next) {
        if (l->kind != LINK || number(l, PW_KEY_LINK_OUTPUT_NODE) != src->id) continue;
        struct object *out = lookup(s, number(l, PW_KEY_LINK_OUTPUT_PORT));
        const struct object *in = lookup(s, number(l, PW_KEY_LINK_INPUT_PORT));
        const struct object *sink = lookup(s, number(l, PW_KEY_LINK_INPUT_NODE));
        if (!l->active || !out || out->kind != PORT || number(out, PW_KEY_NODE_ID) != src->id ||
            !spa_streq(prop(out, PW_KEY_PORT_DIRECTION), "out") || !sink || sink->kind != NODE ||
            !in || in->kind != PORT || number(in, PW_KEY_NODE_ID) != sink->id ||
            !spa_streq(prop(in, PW_KEY_PORT_DIRECTION), "in")) return NULL;
        const char *ch = prop(out, PW_KEY_AUDIO_CHANNEL);
        if (!ch || !*ch || !spa_streq(ch, prop(in, PW_KEY_AUDIO_CHANNEL))) return NULL;
        if (sink->id == s->sink_id ? !onward : !running_sink(&s->outputs, sink->id, serial(sink))) return NULL;
        if (target && sink != target) *mixed = true;
        target = sink;
        if (!out->active) covered++;
        out->active = true;
        if (src->id == s->output_id)
            stereo |= spa_streq(ch, "FL") ? 1u : spa_streq(ch, "FR") ? 2u : 0u;
    }
    if (covered != src->ports || (src->id == s->output_id && stereo != 3)) return NULL;
    return target;
}

static bool streams(const struct session *s, const struct chain *selection)
{
    for (const struct object *o = s->objects; o; o = o->next)
        if (playback(o) && !o->identified) {
            fputs("tonewoodctl: cannot confirm playback stream identity\n", stderr);
            return false;
        }
    /* route() has checked that both outgoing links have one destination. */
    const struct object *destination = NULL;
    if (selection && s->running && supported_rate(s) && !unfinished())
        destination = stream_target(s, lookup(s, s->output_id), false, &(bool){false});
    for (const struct object *o = s->objects; o; o = o->next) {
        if (!playback(o) || o->grouped || o->id == s->output_id) continue;
        bool mixed = false;
        const struct object *sink = stream_target(s, o, destination != NULL, &mixed);
        const char *kind = !sink ? "unknown" : mixed ? "mixed" : sink->id != s->sink_id ? "direct" :
                           selection->bypass ? "bypassed" : "through";
        printf("%s\t", kind);
        if (sink && !mixed) description(s, sink->id == s->sink_id ? destination : sink);
        putchar('\t');
        if (!print_text(prop(o, PW_KEY_APP_NAME), true) && !print_text(prop(o, PW_KEY_APP_ID), true) &&
            !print_text(prop(o, PW_KEY_APP_PROCESS_BINARY), true)) fputs("Unknown application", stdout);
        putchar('\n');
    }
    return !fflush(stdout) && !ferror(stdout);
}

static bool snapshot(struct session *s, int found)
{
    if (found && (found != 1 || !attach(s, 0) || (s->running && !readback(s, NULL)))) {
        fputs("tonewoodctl: cannot confirm host ownership or playback route\n", stderr);
        return false;
    }
    /* A first activation may have created the lock directory during discovery. */
    if (s->lock < 0 && (lstat("tonewood", &(struct stat){0}) == 0 || errno != ENOENT)) {
        fputs("tonewoodctl: runtime directory changed; retry snapshot\n", stderr);
        return false;
    }
    struct chain c;
    bool selected = found && !s->incompatible && editable(s) && s->lock >= 0 &&
                    load_chain(SELECTION, s->route, &c) && same_output(s, &c);
    if (s->streams) return streams(s, selected ? &c : NULL);
    puts("version\t1");
    printf("route\t%s\n", found ? s->base : "inactive");
    if (found) {
        printf("engine_protocol\t%s\ncontroller_protocol\t%s\n", s->protocol, ENGINE_PROTOCOL);
        if (s->updated) puts("engine_updated\t1");
        if (s->incompatible) puts("restart_required\t1");
        if (*s->follow) {
            const char *state = !s->incompatible && !selected && editable(s) ? "failed" : s->follow;
            printf("follow\t%s\nbinding\t%s\n", state, s->route);
        }
        if (output_state(&s->outputs, s->sink_id) == PW_NODE_STATE_ERROR ||
            output_state(&s->outputs, s->output_id) == PW_NODE_STATE_ERROR ||
            output_state(&s->outputs, s->destination_id) == PW_NODE_STATE_ERROR)
            puts("route_error\t1");
        if (s->destination_id) printf("target\t%u:%" PRIu64 "\n", s->cookie, s->target);
        else puts("target\t");
        printf("mode\t%s\nrate\t%d\ncheck\t%s\nrecovery\t%d\n",
               s->mode, s->running && s->rate > 0 ? s->rate : 0,
               !selected ? "unavailable" : s->running ? "cached" : "pending",
               !selected || unfinished());
        if (selected) {
            printf("bypass\t%d\ntrim\t%d\neq\t%d\nir\t%d\ntrim_scale\t%.9g\npreamp_db\t%.9g\nbands\t",
                   c.bypass, !!(c.enabled & (1u << TRIM)), !!(c.enabled & (1u << EQ)),
                   !!(c.enabled & (1u << IR)), c.trim, c.preamp_db);
            print_text(c.bands, false);
            printf("\ngraphic\t%d\ngraphic_preset\t%s\ngraphic_preamp_db\t%.9g\ngraphic_bands\t",
                   c.graphic_enabled, c.curve ? c.curve->id : *c.graphic_bands ? "custom" : "", graphic_preamp(&c));
            print_text(selected_graphic(&c), false);
            if (c.curve && *c.graphic_bands) {
                printf("\ngraphic_custom_preamp_db\t%.9g\ngraphic_custom_bands\t", c.graphic_preamp_db);
                print_text(c.graphic_bands, false);
            }
            printf("\nimpulse\t%s\nimpulse_name\t%s\ncurrent_preset\t%s\npreset_modified\t%d\n",
                   c.impulse, c.impulse_name, c.preset, *c.preset && !preset_matches(&c));
            printf("compression\t%d\ncompression_set\t%d\ncompression_db\t%d\n", !!(c.enabled & (1u << COMPRESSION)),
                   !!c.compression_db, selected_compression(&c));
            printf("warmth\t%d\nwarmth_set\t%d\nwarmth_db\t%d\n", c.warmth_enabled, c.warmth_set, selected_warmth(&c));
            printf("bass\t%d\nbass_set\t%d\nbass_db\t%u\n", !!(c.enabled & (1u << BASS)),
                   !!c.bass_db, selected_bass(&c));
            printf("crossfeed\t%d\ncrossfeed_set\t%d\ncrossfeed_profile\t%s\n", !!(c.enabled & (1u << CROSSFEED)),
                   !!c.crossfeed, crossfeed_name(selected_crossfeed(&c)));
            printf("stereo\t%d\nstereo_set\t%d\nstereo_settings\t%s\n", !!(c.enabled & (1u << STEREO)),
                   !!*c.stereo, *c.stereo ? c.stereo : STEREO_NEUTRAL);
            printf("limiter\t%d\nlimiter_set\t%d\nlimiter_db\t%.1f\n", !!(c.enabled & (1u << LIMITER)),
                   c.limiter_set, selected_ceiling(&c));
            if (*c.impulse) {
                printf("ir_mix\t%u\n", c.ir_mix);
                print_ir_format(c.impulse);
            }
        }
    }
    destinations(s, NULL, NULL);
    list_presets("preset\t");
    if (fflush(stdout) || ferror(stdout)) {
        fputs("tonewoodctl: cannot write snapshot to stdout\n", stderr);
        return false;
    }
    return true;
}

static bool wait_lock(int fd);

static bool command(struct session *s, int argc, char **argv)
{
    if (s->apps) {
        if (!applications_request(s->apps, argc, argv)) return false;
        /* The metadata owner is another process. Wait for its echo, not just a server sync. */
        int64_t end = now_ms() + 2500;
        while (argc == 4 && (pw_properties_get(s->apps->excluded, argv[3]) != NULL) != spa_streq(argv[2], "exclude"))
            if (s->apps->failed || !dispatch(s, end)) return false;
        return applications_print(s->apps);
    }
    if (argc == 2 && spa_streq(argv[1], "list"))
        return destinations(s, NULL, NULL);
    if (argc == 4 && (spa_streq(argv[1], "activate") || spa_streq(argv[1], "resume")))
        return activate(s, argv[2], argv[3], spa_streq(argv[1], "resume"));
    int found = route(s);
    if (s->snapshot)
        return snapshot(s, found);
    if (s->notify_fd >= 0 || (argc == 2 && spa_streq(argv[1], "follow"))) {
        if (found) return false;
        if (!s->supervised) return start_host(s, "--follow", NULL, &(struct chain){0});
        /* The service needs this same lock. Keep the original server connection
         * and verify its peer, not just the PID returned by the manager. */
        if (flock(s->lock, LOCK_UN)) return false;
        int pid = start_service();
        if (pid < 0 || !wait_lock(s->lock) || !sync_core(s) || route(s) != 1 || !attach(s, 0) ||
            !*s->follow || s->incompatible || s->pid != (uint32_t)pid) {
            fputs("tonewoodctl: service start not confirmed; check snapshot before retrying\n", stderr);
            return false;
        }
        return puts(s->base) >= 0;
    }
    bool status = argc == 2 && spa_streq(argv[1], "status");
    if (status && !found) {
        puts("inactive");
        return true;
    }
    bool stop = argc == 3 && spa_streq(argv[2], "deactivate");
    if (found != 1 || !attach(s, 0) ||
        (!status && !spa_streq(s->helper ? argv[2] : argv[1], stop ? s->base : s->route))) {
        fputs("tonewoodctl: stale, missing or unverified host route\n", stderr);
        return false;
    }
    if (stop) return deactivate(s);
    if (s->incompatible) {
        if (status || (argc == 3 && spa_streq(argv[2], "status"))) {
            printf("%s restart_required=1 engine_protocol=%s controller_protocol=%s\n",
                   s->base, s->protocol, ENGINE_PROTOCOL);
            return true;
        }
        fputs("tonewoodctl: engine update requires a restart before editing; stop playback first\n", stderr);
        return false;
    }
    if (status) {
        if (editable(s)) return control(s, "status", NULL);
        printf("%s follow=%s\n", s->base, s->follow);
        return true;
    }
    if (s->helper) return handoff(s);
    if (!editable(s) || s->stale) return false;
    if (argc >= 4) {
        const char *op = argv[2], *expected = NULL;
        if (spa_strstartswith(op, "current-")) {
            op += strlen("current-");
            expected = argv[3];
        }
        if (expected && spa_streq(op, "save"))
            return argc == 5 && preset_edit(s, op, argv[4], NULL, expected);
        if (argc == 5)
            return spa_streq(op, "rename") && preset_edit(s, op, argv[3], argv[4], expected);
        if (spa_streq(op, "save") || spa_streq(op, "replace") || spa_streq(op, "delete"))
            return preset_edit(s, op, argv[3], NULL, expected);
    }
    return argc >= 3 && control(s, argv[2], argc == 4 ? argv[3] : NULL);
}

/* A snapshot, service launcher or confirmation can race a short-lived helper.
 * Wait before reading the graph, never replay a command. */
static bool wait_lock(int fd)
{
    int64_t end = now_ms() + 500;
    int delay = 2;
    while (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        if (errno != EWOULDBLOCK) return false;
        int64_t left = end - now_ms();
        if (left <= 0 || poll(NULL, 0, SPA_MIN(delay, left)) < 0) return false;
        delay = SPA_MIN(delay * 2, 32);
    }
    return true;
}

static bool runtime(struct session *s)
{
    if (!sibling_path(s->host, sizeof s->host, "tonewood"))
        return false;
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || *dir != '/' || chdir(dir) < 0 ||
        (!s->snapshot && mkdir("tonewood", 0700) < 0 && errno != EEXIST))
        return false;
    int fd = open("tonewood", O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 && s->snapshot && errno == ENOENT)
        return true;
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0 || st.st_uid != getuid() || (st.st_mode & 077)) return false;
    bool locked = s->snapshot || s->notify_fd >= 0 ? wait_lock(fd) :
                  flock(fd, s->helper ? LOCK_EX : LOCK_EX | LOCK_NB) == 0;
    if (!locked || fchdir(fd) < 0) return false;
    s->lock = fd;
    return true;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && spa_streq(argv[1], "bypass-guard"))
        return configure_guard(argc == 3 ? argv[2] : NULL) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc >= 2 && spa_streq(argv[1], "autostart"))
        return autostart(argc == 3 ? argv[2] : NULL);
    if (argc < 2 || argc > 5) {
        fputs("usage: tonewoodctl --version | list | presets | graphic-presets | status | snapshot | streams | watch | follow\n"
              "       tonewoodctl check-autoeq PATH\n"
              "       tonewoodctl autostart status|enable|disable\n"
              "       tonewoodctl bypass-guard status|enable|disable\n"
              "       tonewoodctl applications [exclude|restore KEY]\n"
              "       tonewoodctl activate|resume --explicit|--device DESTINATION\n"
              "       tonewoodctl ROUTE verify|bypass|restore|deactivate|trim VALUE|eq BANDS|ir PATH|ir-mix PERCENT\n"
              "       tonewoodctl ROUTE graphic BANDS|ID|custom|off|on\n"
              "       tonewoodctl ROUTE compression DB|warmth DB|bass DB|crossfeed PROFILE|stereo SETTINGS|limiter DB|autoeq PATH\n"
              "       tonewoodctl ROUTE save NAME|load NAME|recall\n"
              "       tonewoodctl ROUTE replace NAME|rename OLD NEW|delete NAME\n"
              "       tonewoodctl ROUTE current-save EXPECTED NEW|current-replace NAME|current-rename OLD NEW|current-delete NAME\n", stderr);
        return EXIT_FAILURE;
    }
    if (argc == 2 && spa_streq(argv[1], "--version")) {
        puts("tonewoodctl " APP_VERSION);
        return EXIT_SUCCESS;
    }
    if (spa_streq(argv[1], "check-autoeq")) {
        if (argc != 3) {
            fputs("usage: tonewoodctl check-autoeq PATH\n", stderr);
            return EXIT_FAILURE;
        }
        struct chain c = {0};
        if (!import_autoeq(argv[2], &c)) return EXIT_FAILURE;
        if (!valid_chain(&c)) {
            fputs("tonewoodctl: AutoEQ: invalid equaliser settings\n", stderr);
            return EXIT_FAILURE;
        }
        return puts(c.graphic_enabled ? "graphic" : "eq") >= 0 && !fflush(stdout) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && spa_streq(argv[1], "graphic-presets"))
        return list_graphic_presets() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && spa_streq(argv[1], "presets"))
        return list_presets("") && !fflush(stdout) && !ferror(stdout) ? EXIT_SUCCESS : EXIT_FAILURE;
    struct session s = {.pidfd = -1, .lock = -1, .notify_fd = -1};
    s.streams = spa_streq(argv[1], "streams");
    if (s.streams && argc != 2) {
        fputs("usage: tonewoodctl streams\n", stderr);
        return EXIT_FAILURE;
    }
    s.snapshot = s.streams || (argc == 2 && spa_streq(argv[1], "snapshot"));
    if (argc == 2 && spa_streq(argv[1], "--service-follow")) {
        s.notify_fd = service_launcher();
        if (s.notify_fd < 0) {
            fputs("tonewoodctl: service launcher failed before readiness notification\n", stderr);
            return EXIT_FAILURE;
        }
    }
    if (argc == 2 && spa_streq(argv[1], "follow") && !supervision(&s.supervised)) {
        fputs("tonewoodctl: cannot start service; check snapshot and systemctl --user status tonewood.service\n", stderr);
        return EXIT_FAILURE;
    }
    struct applications apps = {0};
    if (spa_streq(argv[1], "applications")) s.apps = &apps;
    if (s.snapshot || s.apps)
        setlocale(LC_CTYPE, "C.UTF-8");
    bool subscribe = argc == 2 && spa_streq(argv[1], "watch");
    s.watching = subscribe;
    s.helper = argc == 3 && spa_streq(argv[1], "--switch");
    if (s.helper) alarm(9);
    if (!subscribe && !runtime(&s)) {
        fputs("tonewoodctl: private runtime directory unavailable or busy\n", stderr);
        return EXIT_FAILURE;
    }
    pw_init(NULL, NULL);
    bool discovered = false, ok = false;
    s.loop = pw_loop_new(NULL);
    if (s.loop) {
        pw_loop_enter(s.loop);
        struct pw_context *ctx = pw_context_new(s.loop, NULL, 0);
        if (ctx) {
            discovered = discover(&s, ctx);
            ok = discovered && (subscribe ? watch(&s) : command(&s, argc, argv));
            s.watching = false;
            s.outputs.notify = NULL;
            forget_output(&s.outputs, PW_ID_ANY);
            while (s.objects) removed(&s, s.objects->id);
            pw_context_destroy(ctx);
        }
        pw_loop_leave(s.loop);
        pw_loop_destroy(s.loop);
    }
    if (apps.active) pw_properties_free(apps.active);
    if (apps.excluded) pw_properties_free(apps.excluded);
    pw_deinit();
    if (s.pidfd >= 0) close(s.pidfd);
    if (s.lock >= 0) close(s.lock);
    if (subscribe && !ok)
        fputs("tonewoodctl: cannot monitor PipeWire outputs\n", stderr);
    else if (s.snapshot && !discovered)
        fputs("tonewoodctl: cannot connect to or enumerate PipeWire\n", stderr);
    else if (!ok && !s.snapshot && !s.import_error)
        fputs("tonewoodctl: command rejected or route not confirmed\n", stderr);
    return ok ? (s.pending ? 2 : EXIT_SUCCESS) : EXIT_FAILURE;
}
