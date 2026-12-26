/* Synthetic device events: private null sinks don't have hardware routes. */
#define _GNU_SOURCE
#include "../src/outputs.h"
#include <pipewire/extensions/metadata.h>
#include <assert.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>

/* Stand in for the wire: each bind owns its user data, and requests and
 * barriers get distinct sequence numbers. Deliver replies explicitly. */
static const struct pw_device_events *device_listener;
static const struct pw_proxy_events *proxy_listener;
static const struct pw_metadata_events *metadata_listener;
static int sequence, request, barrier;
static uint32_t route_index;

static int enumerate(struct pw_device *device, int seq, uint32_t id, uint32_t start,
                     uint32_t count, const struct spa_pod *filter)
{
    assert(device && !seq && id == SPA_PARAM_Route && !start && count == UINT32_MAX && !filter);
    route_index = 0;
    return request = ++sequence;
}

#define pw_registry_bind(registry, id, type, version, size) ((void)(registry), (void)(version), calloc(1, size))
#define pw_proxy_get_user_data(proxy) (proxy)
#define pw_proxy_get_type(proxy, version) (*(version) = PW_VERSION_METADATA)
#define pw_proxy_destroy(proxy) free(proxy)
#define pw_proxy_add_listener(proxy, hook, events, data) (proxy_listener = (events))
#define pw_device_add_listener(proxy, hook, events, data) (device_listener = (events), 0)
#define pw_device_enum_params enumerate
#define pw_proxy_sync(proxy, seq) (barrier = ++sequence)
#define pw_metadata_add_listener(proxy, hook, events, data) listen_metadata(events)
static int listen_metadata(const struct pw_metadata_events *events)
{
    metadata_listener = events;
    return 0;
}
#include "../src/outputs.c"

static struct spa_param_info params[] = {
    {.id = SPA_PARAM_EnumRoute, .flags = SPA_PARAM_INFO_READ},
    {.id = SPA_PARAM_Route, .flags = SPA_PARAM_INFO_READWRITE},
};
static struct pw_device_info routes = {
    .change_mask = PW_DEVICE_CHANGE_MASK_PARAMS, .params = params, .n_params = SPA_N_ELEMENTS(params),
};

static struct observation *bind_card(struct outputs *outputs, uint32_t id)
{
    struct spa_dict_item media[] = {{PW_KEY_MEDIA_CLASS, "Audio/Device"}};
    observe_output(outputs, NULL, id, PW_TYPE_INTERFACE_Device, PW_VERSION_DEVICE, &SPA_DICT_INIT_ARRAY(media));
    struct observation *card = outputs->items;
    assert(card && card->id == id);
    device_listener->info(card, &routes);
    return card;
}

static void begin(struct observation *card)
{
    int previous = sequence;
    params[1].flags ^= SPA_PARAM_INFO_SERIAL;
    device_listener->info(card, &routes);
    assert(request == previous + 1 && barrier == previous + 2);
}

static void port(struct observation *card, int seq, int device, enum spa_direction direction,
                 const char *name, const char *label, float volume)
{
    uint64_t buffer[64], props[16];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(props, sizeof props);
    const struct spa_pod *levels = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props,
                                                            SPA_PROP_volume, SPA_POD_Float(volume));
    assert(levels);
    spa_pod_builder_init(&b, buffer, sizeof buffer);
    const struct spa_pod *param = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route,
        SPA_PARAM_ROUTE_direction, SPA_POD_Id(direction), SPA_PARAM_ROUTE_device, SPA_POD_Int(device),
        SPA_PARAM_ROUTE_name, SPA_POD_String(name), SPA_PARAM_ROUTE_description, SPA_POD_String(label),
        SPA_PARAM_ROUTE_props, SPA_POD_Pod(levels));
    assert(param);
    device_listener->param(card, seq, SPA_PARAM_Route, route_index, route_index + 1, param);
    route_index++;
}

static void single(struct observation *card, int device, const char *name, const char *label)
{
    begin(card);
    port(card, request, device, SPA_DIRECTION_OUTPUT, name, label, 1);
    proxy_listener->done(card, barrier);
}

static unsigned notifications;

static void ambiguous(struct outputs *outputs)
{
    assert(outputs->changed && !default_sink(outputs));
    notifications++;
}

static void card_removed(struct outputs *outputs)
{
    char key[OUTPUT_BYTES];
    output_key(outputs, 91, key);
    assert(!*key);
    output_key(outputs, 90, key);
    assert(*key);
    notifications++;
}

static unsigned scheduled, cancelled;

static void recheck(struct outputs *outputs, bool schedule)
{
    assert(outputs->items);
    if (schedule) scheduled++;
    else cancelled++;
}

static void default_events(void)
{
    struct outputs outputs = {.recheck = recheck};
    struct spa_dict_item names[] = {{PW_KEY_METADATA_NAME, "default"}};
    observe_output(&outputs, NULL, 42, PW_TYPE_INTERFACE_Metadata, PW_VERSION_METADATA, &SPA_DICT_INIT_ARRAY(names));
    struct observation *o = outputs.items;
    const struct pw_metadata_events *live = metadata_listener;
    const char *wanted = "default.configured.audio.sink", *actual = "default.audio.sink";
    const char *a = "{\"name\":\"A\"}", *b = "{\"name\":\"B\"}";
    outputs.changed = false;
    live->property(o, 1, wanted, NULL, a);
    live->property(o, 0, "default.configured.audio.source", NULL, a);
    assert(!scheduled && !cancelled);
    live->property(o, 0, wanted, NULL, b);
    assert(scheduled == 1 && !outputs.changed && !default_sink(&outputs));
    live->property(o, 0, actual, NULL, a);
    assert(cancelled == 1 && spa_streq(default_sink(&outputs), "A"));

    outputs.changed = false;
    live->property(o, 0, wanted, NULL, NULL);
    assert(scheduled == 2 && !outputs.changed);
    refresh_default(&outputs);
    int first = barrier;
    refresh_default(&outputs);
    assert(o->refresh && barrier == first && metadata_listener != live);
    metadata_listener->property(o, 0, wanted, NULL, b);
    metadata_listener->property(o, 0, actual, NULL, a);
    proxy_listener->done(o, first);
    assert(!o->refresh && !outputs.changed && scheduled == 2 && cancelled == 1);
    assert(spa_streq(default_sink(&outputs), "A"));

    refresh_default(&outputs);
    live->property(o, 0, actual, NULL, b);
    assert(!o->refresh && cancelled == 2 && spa_streq(default_sink(&outputs), "B"));
    refresh_default(&outputs);
    metadata_listener->property(o, 0, wanted, NULL, a);
    proxy_listener->done(o, barrier);
    assert(!o->refresh && !default_sink(&outputs) && scheduled == 2);
    refresh_default(&outputs);
    forget_output(&outputs, 42);
    assert(!outputs.items);
}

int main(void)
{
    struct outputs outputs = {0};
    struct observation *card = bind_card(&outputs, 42);
    assert(request == 1 && barrier == 2);
    params[0].flags ^= SPA_PARAM_INFO_SERIAL;
    device_listener->info(card, &routes);
    assert(sequence == 2);
    struct observation other = {.outputs = &outputs, .id = 90, .device = 42, .profile = 6, .next = card};
    struct observation sink = {.outputs = &outputs, .id = 91, .next = &other};
    struct observation metadata = {.outputs = &outputs, .metadata = true, .next = &sink};
    outputs.items = &metadata;
    char key[OUTPUT_BYTES], first[OUTPUT_BYTES];
    struct spa_dict_item hw[] = {
        {PW_KEY_DEVICE_API, "alsa"}, {PW_KEY_DEVICE_BUS, "pci"}, {PW_KEY_DEVICE_BUS_PATH, "pci-0000:01:00.1"},
        {PW_KEY_DEVICE_VENDOR_ID, "0x1234"}, {PW_KEY_DEVICE_PRODUCT_ID, "0x5678"},
    };
    struct spa_dict device = SPA_DICT_INIT_ARRAY(hw);
    struct pw_device_info details = {.props = &device, .change_mask = PW_DEVICE_CHANGE_MASK_PROPS};
    device_info(card, &details);
    struct spa_dict_item alsa[] = {
        {PW_KEY_DEVICE_ID, "42"}, {"card.profile.device", "5"}, {"device.profile.name", "analog-stereo"},
    };
    struct spa_dict props = SPA_DICT_INIT_ARRAY(alsa);
    struct pw_node_info info = {.props = &props, .change_mask = PW_NODE_CHANGE_MASK_PROPS};
    node_info(&sink, &info);
    port(card, request, 5, SPA_DIRECTION_INPUT, "capture", "Microphone", 1);
    port(card, request, 6, SPA_DIRECTION_OUTPUT, "digital", "Digital", 1);
    proxy_listener->done(card, barrier);
    assert(spa_streq(connector(&outputs, 90), "Digital"));
    assert(spa_streq(connector(&outputs, 91), "Analogue"));
    output_key(&outputs, 91, key);
    assert(!*key);
    begin(card);
    port(card, request, 6, SPA_DIRECTION_OUTPUT, "digital", "Digital", 1);
    port(card, request, 5, SPA_DIRECTION_OUTPUT, "lineout", "Line Out", 1);
    proxy_listener->done(card, barrier);
    output_key(&outputs, 91, first);
    assert(*first && !strstr(first, "Line Out"));
    outputs.changed = false;
    begin(card);
    port(card, request, 5, SPA_DIRECTION_OUTPUT, "lineout", "Line Out", 0.5f);
    port(card, request, 6, SPA_DIRECTION_OUTPUT, "digital", "Digital", 1);
    proxy_listener->done(card, barrier);
    assert(!outputs.changed && spa_streq(connector(&outputs, 91), "Line Out"));

    /* Only the profile device with contradictory technical names is ambiguous. */
    other.identity = sink.identity; /* Borrow the same hardware profile for device 6. */
    char digital[OUTPUT_BYTES];
    output_key(&outputs, 90, digital);
    assert(*digital);
    const char *ports[] = {"lineout", "headphones"};
    for (unsigned i = 0; i < 2; i++) {
        begin(card);
        port(card, request, 5, SPA_DIRECTION_OUTPUT, ports[i], "Output", 1);
        port(card, request, 5, SPA_DIRECTION_OUTPUT, ports[1 - i], "Output", 1);
        if (i) port(card, request, 5, SPA_DIRECTION_OUTPUT, ports[i], "Output", 1);
        port(card, request, 6, SPA_DIRECTION_OUTPUT, "digital", "Digital", 1);
        proxy_listener->done(card, barrier);
        output_key(&outputs, 91, key);
        assert(!*key && spa_streq(connector(&outputs, 91), "Analogue"));
        output_key(&outputs, 90, key);
        assert(spa_streq(key, digital));
    }
    other.identity = NULL;
    begin(card);
    port(card, request, 5, SPA_DIRECTION_OUTPUT, "lineout", "Sortie", 1);
    port(card, request, 5, SPA_DIRECTION_OUTPUT, "lineout", "Line Out", 1);
    port(card, request, 6, SPA_DIRECTION_OUTPUT, "digital", "Digital", 1);
    output_key(&outputs, 91, key);
    assert(!*key);
    proxy_listener->done(card, barrier);
    output_key(&outputs, 91, key);
    assert(spa_streq(key, first));
    outputs.changed = false;

    /* The surviving port is unchanged. Only the omitted one invalidates. */
    begin(card);
    port(card, request, 6, SPA_DIRECTION_OUTPUT, "digital", "Digital", 1);
    output_key(&outputs, 91, key);
    assert(!outputs.changed && spa_streq(key, first));
    proxy_listener->done(card, barrier);
    output_key(&outputs, 91, key);
    assert(outputs.changed && !*key && spa_streq(connector(&outputs, 91), "Analogue"));
    assert(spa_streq(connector(&outputs, 90), "Digital"));

    /* A superseded reply must not populate or complete the new empty map. */
    outputs.changed = false;
    begin(card);
    int stale = request, done = barrier;
    port(card, stale, 5, SPA_DIRECTION_OUTPUT, "lineout", "Line Out", 1);
    begin(card);
    port(card, stale, 6, SPA_DIRECTION_OUTPUT, "digital", "Digital", 1);
    proxy_listener->done(card, done);
    assert(!outputs.changed && spa_streq(connector(&outputs, 90), "Digital"));
    proxy_listener->done(card, barrier);
    assert(outputs.changed && !connector(&outputs, 90) && !card->routes->dict.n_items);
    outputs.changed = false;
    begin(card);
    proxy_listener->done(card, barrier);
    assert(!outputs.changed);

    single(card, 5, "lineout", "Line Out");
    outputs.changed = false;
    single(card, 5, "lineout", "Sortie");
    output_key(&outputs, 91, key);
    assert(outputs.changed && spa_streq(key, first));
    outputs.changed = false;
    single(card, 5, "headphones", "Sortie");
    output_key(&outputs, 91, key);
    assert(outputs.changed && *key && !spa_streq(key, first));
    single(card, 5, "headphones", "Headphones");
    assert(spa_streq(connector(&outputs, 91), "Headphones"));
    single(card, 5, "lineout", "Line Out");
    alsa[2].value = "analog-surround";
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(*key && !spa_streq(key, first));
    alsa[2].value = "analog-stereo";
    card->id = 43;
    alsa[0].value = "43";
    alsa[1].value = "8";
    node_info(&sink, &info);
    single(card, 8, "lineout", "New label");
    output_key(&outputs, 91, key);
    assert(spa_streq(key, first));
    struct observation duplicate = sink;
    duplicate.id = 92;
    outputs.items = &duplicate;
    duplicate.next = &metadata;
    output_key(&outputs, 91, key);
    assert(!*key);
    outputs.items = &metadata;

    /* The same registry ID and route index can belong to different hardware. */
    forget_output(&outputs, 43);
    card = bind_card(&outputs, 43);
    hw[2].value = "pci-0000:02:00.1";
    device_info(card, &details);
    single(card, 8, "lineout", "Replacement");
    output_key(&outputs, 91, key);
    assert(!*key && spa_streq(connector(&outputs, 91), "Analogue"));
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(*key && !spa_streq(key, first));
    hw[1].value = "usb";
    device_info(card, &details);
    output_key(&outputs, 91, key);
    assert(!*key);
    hw[2] = (struct spa_dict_item){PW_KEY_DEVICE_SERIAL, "Generic_USB_Audio"};
    device_info(card, &details);
    output_key(&outputs, 91, key);
    assert(!*key);
    hw[2].value = "Demo_USB_AB1234";
    device_info(card, &details);
    output_key(&outputs, 91, key);
    assert(*key && !spa_streq(key, first));

    /* Losing Route itself cancels the outstanding enumeration. */
    begin(card);
    port(card, request, 8, SPA_DIRECTION_OUTPUT, "lineout", "New label", 1);
    struct pw_device_info missing = routes;
    missing.n_params = 1;
    outputs.changed = false;
    device_listener->info(card, &missing);
    output_key(&outputs, 91, key);
    assert(outputs.changed && !*key && spa_streq(connector(&outputs, 91), "Analogue"));
    outputs.changed = false;
    proxy_listener->done(card, barrier);
    assert(!outputs.changed);

    struct spa_dict_item wireless[] = {{PW_KEY_DEVICE_API, "bluez5"}, {PW_KEY_DEVICE_ID, "43"},
        {"api.bluez5.profile", "a2dp-sink"}, {PW_KEY_NODE_NAME, "bluez_output.demo.1"}};
    props = SPA_DICT_INIT_ARRAY(wireless);
    node_info(&sink, &info);
    assert(spa_streq(connector(&outputs, 91), "Bluetooth"));
    output_key(&outputs, 91, key);
    assert(!*key);
    const struct spa_dict_item bluez[] = {{PW_KEY_DEVICE_API, "bluez5"}, {"api.bluez5.address", "02:00:00:00:00:AB"}};
    device = SPA_DICT_INIT_ARRAY(bluez);
    device_info(card, &details);
    output_key(&outputs, 91, first);
    assert(*first);
    wireless[1] = (struct spa_dict_item){"api.bluez5.address", "02:00:00:00:00:ab"};
    wireless[3].value = "bluez_output.demo.9";
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(spa_streq(key, first));
    wireless[2].value = "headset-head-unit";
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(*key && !spa_streq(key, first));
    /* A cardless peer stays identifiable, but an attached node must not
     * fall back to its own address on conflicting routes or card loss. */
    node_info(&other, &info);
    struct spa_dict_item attached[] = {
        {PW_KEY_DEVICE_API, "bluez5"}, {PW_KEY_DEVICE_ID, "43"}, {"card.profile.device", "8"},
        {"api.bluez5.profile", "a2dp-sink"}, {"api.bluez5.address", "02:00:00:00:00:ab"},
    };
    props = SPA_DICT_INIT_ARRAY(attached);
    node_info(&sink, &info);
    begin(card);
    port(card, request, 8, SPA_DIRECTION_OUTPUT, "speaker", "Speaker", 1);
    port(card, request, 8, SPA_DIRECTION_OUTPUT, "headset", "Headset", 1);
    proxy_listener->done(card, barrier);
    output_key(&outputs, 91, key);
    assert(!*key);
    single(card, 8, "speaker", "Speaker");
    output_key(&outputs, 91, key);
    assert(*key && !spa_streq(key, first));
    outputs.notify = card_removed;
    forget_output(&outputs, 43);
    assert(notifications == 1);
    notifications = 0;
    outputs.notify = NULL;
    card = bind_card(&outputs, 43);
    single(card, 8, "headset", "Headset");
    device_info(card, &details);
    info.change_mask = PW_NODE_CHANGE_MASK_STATE;
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(!*key);
    outputs.changed = false;
    info.change_mask = PW_NODE_CHANGE_MASK_PROPS;
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(outputs.changed && *key && strstr(key, "~headset"));

    /* A new controller can see fresh node properties before the card returns.
     * Neither the absent card nor a different device reusing its ID is cardless. */
    forget_output(&outputs, 43);
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(!*key);
    card = bind_card(&outputs, 43);
    device = SPA_DICT_INIT_ARRAY(hw);
    device_info(card, &details);
    single(card, 8, "headset", "Headset");
    output_key(&outputs, 91, key);
    assert(!*key);
    forget_output(&outputs, 43);
    card = bind_card(&outputs, 43);
    device = SPA_DICT_INIT_ARRAY(bluez);
    device_info(card, &details);
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(!*key);
    outputs.changed = false;
    proxy_listener->done(card, barrier); /* Even an empty first map completes identification. */
    output_key(&outputs, 91, key);
    assert(outputs.changed && spa_streq(key, first));
    begin(card);
    port(card, request, 8, SPA_DIRECTION_OUTPUT, "speaker", "Speaker", 1);
    output_key(&outputs, 91, key);
    assert(spa_streq(key, first)); /* Retain the complete map during a refresh. */
    proxy_listener->done(card, barrier);
    output_key(&outputs, 91, key);
    assert(*key && strstr(key, "~speaker"));
    /* An advertised but unreadable Route is not a confirmed absence. */
    params[1].flags = 0;
    device_info(card, &routes);
    output_key(&outputs, 91, key);
    assert(!*key);
    device_info(card, &missing);
    output_key(&outputs, 91, key);
    assert(spa_streq(key, first));
    params[1].flags = SPA_PARAM_INFO_READWRITE;
    device_info(card, &routes);
    spa_clear_ptr(other.identity, pw_properties_free);

    props = SPA_DICT_INIT_ARRAY(wireless);
    wireless[1].value = "unknown";
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(!*key);
    char long_name[OUTPUT_BYTES + 1];
    memset(long_name, 'x', OUTPUT_BYTES);
    long_name[OUTPUT_BYTES] = 0;
    struct spa_dict_item logical[] = {{PW_KEY_NODE_VIRTUAL, "true"}, {PW_KEY_NODE_NAME, long_name}};
    props = SPA_DICT_INIT_ARRAY(logical);
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(!*key);
    logical[1].value = "../../unsafe";
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(!*key);
    logical[1].value = "device~profile";
    node_info(&sink, &info);
    output_key(&outputs, 91, key);
    assert(!*key);
    pw_properties_free(sink.identity);
    begin(card);
    forget_output(&outputs, card->id);

    outputs.changed = false;
    property(&metadata, 0, "default.configured.audio.sink", NULL, "{\"name\":\"offline\"}");
    property(&metadata, 1, "default.audio.sink", NULL, "{\"name\":\"not global\"}");
    assert(!outputs.changed && !default_sink(&outputs));
    property(&metadata, 0, "default.audio.sink", NULL, "{\"name\":\"online\"}");
    assert(outputs.changed && spa_streq(default_sink(&outputs), "online"));
    struct spa_dict_item names[] = {{PW_KEY_METADATA_NAME, "default"}};
    outputs.changed = false;
    outputs.notify = ambiguous;
    observe_output(&outputs, NULL, 97, PW_TYPE_INTERFACE_Metadata, PW_VERSION_METADATA, &SPA_DICT_INIT_ARRAY(names));
    assert(notifications == 1 && !default_sink(&outputs));
    outputs.notify = NULL;
    outputs.changed = false;
    forget_output(&outputs, 97);
    assert(outputs.changed && spa_streq(default_sink(&outputs), "online"));
    property(&metadata, 0, "default.audio.sink", NULL, "not an object");
    assert(!default_sink(&outputs));
    property(&metadata, 0, "default.audio.sink", NULL, "{\"name\":\"online\"}");
    property(&metadata, 0, NULL, NULL, NULL);
    assert(!default_sink(&outputs));
    default_events();
    return 0;
}
