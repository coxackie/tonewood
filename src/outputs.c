#define _GNU_SOURCE
#include "outputs.h"

#include <pipewire/extensions/metadata.h>
#include <spa/param/format.h>
#include <spa/param/route.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <spa/utils/json.h>
#include <netinet/ether.h>
#include <stdio.h>
#include <stdlib.h>

/* Each relevant global has one proxy. Its user data and listener live until
 * registry removal or client teardown, whichever comes first. */
struct observation {
    struct observation *next;
    struct outputs *outputs;
    struct pw_proxy *proxy, *refresh;
    struct spa_hook hook, proxy_hook;
    uint32_t id, device, profile, route_flags;
    int route_seq, route_sync;
    uint64_t serial;
    enum pw_node_state state;
    bool effects, metadata, player, conflict, received, stale, routes_known, sink;
    int32_t rate;
    char *name;
    const char *transport;
    struct pw_properties *identity, *routes, *pending_routes;
};

static void changed(struct outputs *outputs)
{
    outputs->changed = true;
    if (outputs->notify)
        outputs->notify(outputs);
}

static int effective_property(void *data, uint32_t subject, const char *key, const char *type, const char *value)
{
    struct observation *o = data;
    (void)type;
    if (subject != PW_ID_CORE || (key && !spa_streq(key, "default.audio.sink")))
        return 0;
    o->received = true;
    char name[1024];
    const char *next = key && value && spa_json_str_object_find(value, strlen(value), "name",
                        name, sizeof name) > 0 && *name ? name : NULL;
    if (!spa_streq(o->name, next)) {
        free(o->name);
        o->name = next ? strdup(next) : NULL;
        changed(o->outputs);
    }
    return 0;
}

static int property(void *data, uint32_t subject, const char *key, const char *type, const char *value)
{
    struct observation *o = data;
    /* The preference is only a hint. A live effective change supersedes
     * both the timer and any outstanding read of the previous default. */
    if (subject == PW_ID_CORE && o->outputs->recheck) {
        if (spa_streq(key, "default.configured.audio.sink")) {
            o->outputs->recheck(o->outputs, true);
        } else if (!key || spa_streq(key, "default.audio.sink")) {
            o->outputs->recheck(o->outputs, false);
            spa_clear_ptr(o->refresh, pw_proxy_destroy);
        }
    }
    return effective_property(data, subject, key, type, value);
}

static struct observation *default_metadata(const struct outputs *outputs)
{
    struct observation *metadata = NULL;
    for (struct observation *o = outputs->items; o; o = o->next) {
        if (!o->metadata)
            continue;
        if (metadata)
            return NULL;
        metadata = o;
    }
    return metadata;
}

const char *default_sink(const struct outputs *outputs)
{
    const struct observation *metadata = default_metadata(outputs);
    return metadata ? metadata->name : NULL;
}

uint32_t effective_sink(const struct outputs *outputs, uint64_t *serial)
{
    const char *name = default_sink(outputs);
    const struct observation *match = NULL;
    *serial = 0;
    for (struct observation *o = outputs->items; name && o; o = o->next) {
        if (!o->identity || o->routes || !spa_streq(name, pw_properties_get(o->identity, PW_KEY_NODE_NAME)))
            continue;
        if (match) return 0;
        match = o;
    }
    if (!match || !match->serial) return 0;
    *serial = match->serial;
    return match->id;
}

/* The registry only carries a subset of these properties. Replace missing
 * values too: an earlier profile must not survive a new info event. */
static bool capture(struct observation *o, const struct spa_dict *props, const char *const *keys)
{
    if (!o->identity && !(o->identity = pw_properties_new(NULL, NULL)))
        return false;
    bool update = false;
    for (; *keys; keys++)
        update |= pw_properties_set(o->identity, *keys, spa_dict_lookup(props, *keys)) > 0;
    return update;
}

/* Route has no end marker, and an empty enumeration emits no params at all.
 * Keep the last complete map visible until the matching device barrier. */
static void routes_done(void *data, int seq)
{
    struct observation *o = data;
    if (!o->pending_routes || seq != o->route_sync)
        return;
    struct pw_properties *old = o->routes;
    o->routes = o->pending_routes;
    o->pending_routes = NULL;
    bool update = !o->routes_known || old->dict.n_items != o->routes->dict.n_items;
    o->routes_known = true;
    const struct spa_dict_item *item;
    spa_dict_for_each(item, &old->dict)
        if (!spa_streq(item->value, pw_properties_get(o->routes, item->key))) {
            update = true;
            break;
        }
    pw_properties_free(old);
    if (update) changed(o->outputs);
}

/* No Route parameter is conclusive; an unreadable or failed query is not. */
static void clear_routes(struct observation *o, bool known)
{
    spa_clear_ptr(o->pending_routes, pw_properties_free);
    if (o->routes_known != known || o->routes->dict.n_items) {
        o->routes_known = known;
        pw_properties_clear(o->routes);
        changed(o->outputs);
    }
}

static void refresh_routes(struct observation *o)
{
    struct pw_device *device = (struct pw_device *)o->proxy;
    spa_clear_ptr(o->pending_routes, pw_properties_free);
    if ((o->route_seq = pw_device_enum_params(device, 0, SPA_PARAM_Route, 0, UINT32_MAX, NULL)) < 0 ||
        (o->route_sync = pw_proxy_sync(o->proxy, 0)) < 0 ||
        !(o->pending_routes = pw_properties_new(NULL, NULL)))
        clear_routes(o, false);
}

static void device_info(void *data, const struct pw_device_info *info)
{
    static const char *const keys[] = {PW_KEY_DEVICE_API, PW_KEY_DEVICE_BUS, PW_KEY_DEVICE_BUS_PATH,
        PW_KEY_DEVICE_VENDOR_ID, PW_KEY_DEVICE_PRODUCT_ID, PW_KEY_DEVICE_SERIAL, "api.bluez5.address", NULL};
    struct observation *o = data;
    if ((info->change_mask & PW_DEVICE_CHANGE_MASK_PROPS) && info->props && capture(o, info->props, keys))
        changed(o->outputs);
    if (info->change_mask & PW_DEVICE_CHANGE_MASK_PARAMS) {
        const struct spa_param_info *route = NULL;
        for (uint32_t i = 0; i < info->n_params; i++)
            if (info->params[i].id == SPA_PARAM_Route)
                route = &info->params[i];
        /* The bind already requested the initial snapshot. */
        if (!route || !(route->flags & SPA_PARAM_INFO_READ))
            clear_routes(o, !route);
        else if (o->route_flags != SPA_ID_INVALID && o->route_flags != route->flags)
            refresh_routes(o);
        o->route_flags = route ? route->flags : 0;
    }
}

static void node_format(void *data, int seq, uint32_t id, uint32_t index, uint32_t next,
                        const struct spa_pod *param)
{
    struct observation *o = data;
    (void)seq;
    (void)index;
    (void)next;
    if (id != SPA_PARAM_Format) return;
    int32_t rate = 0;
    const struct spa_pod_prop *p = param ? spa_pod_find_prop(param, NULL, SPA_FORMAT_AUDIO_rate) : NULL;
    if (p) spa_pod_get_int(&p->value, &rate);
    if (rate != o->rate) {
        o->rate = rate;
        changed(o->outputs);
    }
}

static void node_info(void *data, const struct pw_node_info *info)
{
    struct observation *o = data;
    if (o->outputs->resident && !o->effects && info->props && (info->change_mask & PW_NODE_CHANGE_MASK_PROPS)) {
        const struct spa_dict *p = info->props;
        bool conflict = spa_atob(spa_dict_lookup(p, PW_KEY_NODE_EXCLUSIVE)) ||
                        (!o->player && spa_atob(spa_dict_lookup(p, "filter.smart")));
        if (o->conflict != conflict) {
            o->conflict = conflict;
            changed(o->outputs);
        }
    }
    if (o->player) return;
    if (info->change_mask & PW_NODE_CHANGE_MASK_STATE) {
        /* Ignore idle <-> suspended and ordinary player churn without a route. */
        bool update = (o->state == PW_NODE_STATE_RUNNING) != (info->state == PW_NODE_STATE_RUNNING) ||
                      (o->state == PW_NODE_STATE_ERROR) != (info->state == PW_NODE_STATE_ERROR);
        o->state = info->state;
        if (o->state == PW_NODE_STATE_SUSPENDED) o->rate = 0;
        if (update)
            for (struct observation *p = o->outputs->items; p; p = p->next)
                if (p->effects) {
                    changed(o->outputs);
                    break;
                }
    }
    if (!(info->change_mask & PW_NODE_CHANGE_MASK_PROPS) || !info->props)
        return;
    static const char *const keys[] = {PW_KEY_NODE_NAME, PW_KEY_NODE_VIRTUAL, PW_KEY_DEVICE_API,
        "device.profile.name", "api.bluez5.address", "api.bluez5.profile", NULL};
    const struct spa_dict *p = info->props;
    bool update = !o->effects && capture(o, p, keys);
    uint64_t serial;
    o->sink = !o->effects && spa_streq(spa_dict_lookup(p, PW_KEY_MEDIA_CLASS), "Audio/Sink") &&
              !spa_dict_lookup(p, PW_KEY_NODE_LINK_GROUP) && !spa_atob(spa_dict_lookup(p, "filter.smart")) &&
              spa_atou64(spa_dict_lookup(p, PW_KEY_OBJECT_SERIAL), &serial, 10) && serial == o->serial;
    const char *api = spa_dict_lookup(p, PW_KEY_DEVICE_API);
    const char *profile = spa_dict_lookup(p, "device.profile.name");
    const char *name = spa_dict_lookup(p, PW_KEY_NODE_NAME);
    const char *transport = spa_streq(api, "bluez5") || (name && spa_strstartswith(name, "bluez_output.")) ?
                            "Bluetooth" : profile && spa_strstartswith(profile, "hdmi-") ? "HDMI / DisplayPort" :
                            profile && spa_strstartswith(profile, "analog-") ? "Analogue" : NULL;
    uint32_t device = PW_ID_ANY, index = PW_ID_ANY;
    spa_atou32(spa_dict_lookup(p, PW_KEY_DEVICE_ID), &device, 10);
    spa_atou32(spa_dict_lookup(p, "card.profile.device"), &index, 10);
    update |= o->stale || o->device != device || o->profile != index || !spa_streq(o->transport, transport);
    o->stale = false;
    o->device = device;
    o->profile = index;
    o->transport = transport;
    if (update) changed(o->outputs);
}

/* A card can expose several outputs. Match only the selected Route for the
 * node's profile device, never an arbitrary possible port from EnumRoute. */
static void active_route(void *data, int seq, uint32_t id, uint32_t index, uint32_t next,
                         const struct spa_pod *param)
{
    struct observation *o = data;
    (void)index;
    (void)next;
    if (!o->pending_routes || seq != o->route_seq)
        return;
    int32_t device;
    uint32_t direction;
    const char *label = NULL, *name = NULL;
    if (!param || id != SPA_PARAM_Route || spa_pod_parse_object(param, SPA_TYPE_OBJECT_ParamRoute, NULL,
            SPA_PARAM_ROUTE_direction, SPA_POD_Id(&direction), SPA_PARAM_ROUTE_device, SPA_POD_Int(&device),
            SPA_PARAM_ROUTE_description, SPA_POD_OPT_String(&label), SPA_PARAM_ROUTE_name, SPA_POD_OPT_String(&name)) < 0 ||
        direction != SPA_DIRECTION_OUTPUT || device < 0)
        return;
    char key[16];
    snprintf(key, sizeof key, "port.%d", device);
    /* An empty name stays invalid for this enumeration. Unlike a missing
     * entry it fails compose() even for Bluetooth's optional connector. */
    const char *previous = pw_properties_get(o->pending_routes, key);
    if (previous && (!*previous || !spa_streq(previous, name))) {
        name = "";
        label = NULL;
    }
    pw_properties_set(o->pending_routes, key, name ? name : "");
    pw_properties_set(o->pending_routes, key + strlen("port."), label && *label ? label : NULL);
}

static const struct observation *find(const struct outputs *outputs, uint32_t id)
{
    for (struct observation *o = outputs->items; o; o = o->next)
        if (o->id == id)
            return o;
    return NULL;
}

static bool compose(char *key, const char *const *parts, unsigned count)
{
    size_t used = 0;
    for (unsigned i = 0; i < count; i++) {
        const char *part = parts[i];
        size_t len = part ? strspn(part, OUTPUT_CHARS) : 0;
        if (!len || part[len] || used + len + !!i >= OUTPUT_BYTES)
            return false;
        if (i) key[used++] = '~';
        memcpy(key + used, part, len);
        used += len;
    }
    key[used] = 0;
    return true;
}

static bool identify(const struct observation *node, char *key)
{
    if (!node || !node->identity || node->routes || node->stale)
        return false;
    const struct pw_properties *n = node->identity;
    const struct observation *card = find(node->outputs, node->device);
    const struct pw_properties *routes = card ? card->routes : NULL;
    const struct pw_properties *d = routes ? card->identity : NULL;
    const char *profile = pw_properties_get(n, "device.profile.name");
    char index[16];
    snprintf(index, sizeof index, "port.%u", node->profile);
    const char *port = routes ? pw_properties_get(routes, index) : NULL;
    bool bluez = d && spa_streq(pw_properties_get(d, PW_KEY_DEVICE_API), "bluez5");
    if (spa_streq(node->transport, "Bluetooth") || bluez) {
        /* A surviving node must not inherit the cardless checkpoint while its card is missing. */
        if (node->device != PW_ID_ANY && (!bluez || !card->routes_known))
            return false;
        const char *address = pw_properties_get(n, "api.bluez5.address");
        const char *device = d ? pw_properties_get(d, "api.bluez5.address") : NULL;
        const char *role = pw_properties_get(n, "api.bluez5.profile");
        if (!address) address = device;
        struct ether_addr mac;
        char canonical[18];
        if (!address || strlen(address) != 17 || (device && strcasecmp(address, device)) ||
            !ether_aton_r(address, &mac) || !strcasecmp(address, "ff:ff:ff:ff:ff:ff") ||
            spa_streq(address, "00:00:00:00:00:00"))
            return false;
        const char *parts[] = {"bluez", ether_ntoa_r(&mac, canonical), role ? role : profile, port};
        return compose(key, parts, port ? 4 : 3);
    }
    if (node->device == PW_ID_ANY && !pw_properties_get(n, PW_KEY_DEVICE_API) &&
        pw_properties_get_bool(n, PW_KEY_NODE_VIRTUAL, false)) {
        const char *parts[] = {"virtual", pw_properties_get(n, PW_KEY_NODE_NAME), profile};
        return compose(key, parts, profile ? 3 : 2);
    }
    if (!d || !spa_streq(pw_properties_get(d, PW_KEY_DEVICE_API), "alsa"))
        return false;
    const char *bus = pw_properties_get(d, PW_KEY_DEVICE_BUS);
    const char *hardware = NULL;
    if (spa_streq(bus, "pci"))
        hardware = pw_properties_get(d, PW_KEY_DEVICE_BUS_PATH);
    else if (spa_streq(bus, "usb")) {
        /* ID_SERIAL can be just vendor_model. Decline weak or placeholder suffixes. */
        hardware = pw_properties_get(d, PW_KEY_DEVICE_SERIAL);
        const char *suffix = hardware ? strrchr(hardware, '_') : NULL;
        suffix = suffix ? suffix + 1 : hardware;
        if (!suffix || strlen(suffix) < 4 || !strpbrk(suffix, "0123456789") ||
            strspn(suffix, "0") == strlen(suffix))
            return false;
    }
    const char *parts[] = {bus, hardware, pw_properties_get(d, PW_KEY_DEVICE_VENDOR_ID),
                           pw_properties_get(d, PW_KEY_DEVICE_PRODUCT_ID), profile, port};
    return compose(key, parts, SPA_N_ELEMENTS(parts));
}

void output_key(const struct outputs *outputs, uint32_t id, char key[OUTPUT_BYTES])
{
    char other[OUTPUT_BYTES];
    if (!identify(find(outputs, id), key)) {
        *key = 0;
        return;
    }
    for (const struct observation *o = outputs->items; o; o = o->next)
        if (o->id != id && identify(o, other) && spa_streq(key, other)) {
            *key = 0;
            return;
        }
}

bool output_conflict(const struct outputs *outputs)
{
    for (const struct observation *o = outputs->items; o; o = o->next)
        if (o->conflict) return true;
    return false;
}

int32_t output_rate(const struct outputs *outputs, uint32_t id)
{
    const struct observation *o = find(outputs, id);
    return o ? o->rate : 0;
}

enum pw_node_state output_state(const struct outputs *outputs, uint32_t id)
{
    const struct observation *o = find(outputs, id);
    return o ? o->state : PW_NODE_STATE_CREATING;
}

bool running_sink(const struct outputs *outputs, uint32_t id, uint64_t serial)
{
    const struct observation *o = find(outputs, id);
    return o && o->sink && serial && o->serial == serial && o->state == PW_NODE_STATE_RUNNING;
}

const char *connector(const struct outputs *outputs, uint32_t id)
{
    const struct observation *node = find(outputs, id);
    if (!node)
        return NULL;
    const struct observation *card = find(outputs, node->device);
    if (card && card->routes && node->profile != PW_ID_ANY && !spa_streq(node->transport, "Bluetooth")) {
        char key[16];
        snprintf(key, sizeof key, "%u", node->profile);
        const char *label = pw_properties_get(card->routes, key);
        if (label)
            return label;
    }
    return node->transport;
}

void observe_output(struct outputs *outputs, struct pw_registry *registry, uint32_t id,
                    const char *type, uint32_t version, const struct spa_dict *props)
{
    static const struct pw_metadata_events metadata_events = {
        .version = PW_VERSION_METADATA_EVENTS, .property = property,
    };
    static const struct pw_node_events node_events = {
        .version = PW_VERSION_NODE_EVENTS, .info = node_info, .param = node_format,
    };
    static const struct pw_device_events device_events = {
        .version = PW_VERSION_DEVICE_EVENTS, .info = device_info, .param = active_route,
    };
    static const struct pw_proxy_events proxy_events = {
        .version = PW_VERSION_PROXY_EVENTS, .done = routes_done,
    };
    const char *media = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
    const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
    bool metadata = spa_streq(type, PW_TYPE_INTERFACE_Metadata) &&
                    spa_streq(spa_dict_lookup(props, PW_KEY_METADATA_NAME), "default");
    bool device = spa_streq(type, PW_TYPE_INTERFACE_Device) && spa_streq(media, "Audio/Device");
    bool effects = spa_streq(name, SINK_NAME) || spa_streq(name, OUTPUT_NAME);
    bool player = outputs->resident && !effects && spa_streq(media, "Stream/Output/Audio");
    if (!metadata && !device && !(spa_streq(type, PW_TYPE_INTERFACE_Node) &&
                                  (effects || player || spa_streq(media, "Audio/Sink"))))
        return;
    uint32_t supported = metadata ? PW_VERSION_METADATA : device ? PW_VERSION_DEVICE : PW_VERSION_NODE;
    void *proxy = pw_registry_bind(registry, id, type, SPA_MIN(version, supported), sizeof(struct observation));
    if (!proxy)
        return;
    struct observation *o = pw_proxy_get_user_data(proxy);
    *o = (struct observation){.id = id, .proxy = proxy, .outputs = outputs, .next = outputs->items,
                              .device = PW_ID_ANY, .profile = PW_ID_ANY, .metadata = metadata, .effects = effects};
    o->player = player;
    outputs->items = o;
    spa_atou64(spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL), &o->serial, 10);
    if (metadata) {
        outputs->registry = registry;
        pw_metadata_add_listener(proxy, &o->hook, &metadata_events, o);
        changed(outputs);
    } else if (device) {
        o->route_flags = SPA_ID_INVALID;
        o->routes = pw_properties_new(NULL, NULL);
        if (o->routes && pw_device_add_listener(proxy, &o->hook, &device_events, o) >= 0) {
            pw_proxy_add_listener(proxy, &o->proxy_hook, &proxy_events, o);
            /* Queue both requests ahead of the controller's second core sync. */
            refresh_routes(o);
        }
    } else {
        pw_node_add_listener(proxy, &o->hook, &node_events, o);
        if (outputs->resident && !effects && !player)
            pw_node_subscribe_params(proxy, (uint32_t[]){SPA_PARAM_Format}, 1);
    }
}

static void refresh_done(void *data, int seq)
{
    struct observation *o = data;
    (void)seq;
    spa_clear_ptr(o->refresh, pw_proxy_destroy);
    if (!o->received) effective_property(o, PW_ID_CORE, NULL, NULL, NULL);
}

void refresh_default(struct outputs *outputs)
{
    /* Keep the subscription and active links intact if the reply is unchanged.
     * The temporary listener ignores replayed preferences so it cannot poll. */
    static const struct pw_metadata_events events = {
        .version = PW_VERSION_METADATA_EVENTS, .property = effective_property,
    };
    static const struct pw_proxy_events proxy_events = {
        .version = PW_VERSION_PROXY_EVENTS, .done = refresh_done,
    };
    struct observation *o = default_metadata(outputs);
    if (!o || o->refresh) return;
    uint32_t version;
    pw_proxy_get_type(o->proxy, &version);
    o->refresh = pw_registry_bind(outputs->registry, o->id, PW_TYPE_INTERFACE_Metadata, version, sizeof(struct spa_hook));
    if (!o->refresh) return;
    o->received = false;
    pw_proxy_add_listener(o->refresh, &o->proxy_hook, &proxy_events, o);
    if (pw_metadata_add_listener((struct pw_metadata *)o->refresh, pw_proxy_get_user_data(o->refresh), &events, o) < 0 ||
        pw_proxy_sync(o->refresh, 0) < 0)
        spa_clear_ptr(o->refresh, pw_proxy_destroy);
}

void forget_output(struct outputs *outputs, uint32_t id)
{
    for (struct observation **p = &outputs->items; *p;) {
        struct observation *o = *p;
        if (o->id != id && id != PW_ID_ANY) {
            p = &o->next;
            continue;
        }
        /* Invalidate only a resolved sink, not one of two ambiguous names.
         * A same-name replacement must wait for a fresh default. */
        uint64_t serial;
        if (outputs->resident && id != PW_ID_ANY && o->identity && !o->routes && effective_sink(outputs, &serial) == id)
            spa_clear_ptr(default_metadata(outputs)->name, free);
        *p = o->next;
        /* Keep node names for default resolution. A lost card is not a
         * cardless node, and its ID can be reused before fresh node props. */
        if (o->routes)
            for (struct observation *node = outputs->items; node; node = node->next)
                if (node->device == o->id) {
                    node->device = node->profile = PW_ID_ANY;
                    node->stale = true;
                }
        changed(outputs);
        if (o->pending_routes)
            pw_properties_free(o->pending_routes);
        if (o->routes)
            pw_properties_free(o->routes);
        if (o->identity)
            pw_properties_free(o->identity);
        free(o->name);
        if (o->refresh) pw_proxy_destroy(o->refresh);
        pw_proxy_destroy(o->proxy);
    }
}
