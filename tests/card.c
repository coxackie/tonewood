/* Synthetic ALSA-like Route events over the real client-device protocol.
 * The private test driver supplies a separate null sink and a command pipe. */
#define _GNU_SOURCE
#include <assert.h>
#include <pipewire/pipewire.h>
#include <spa/monitor/utils.h>
#include <spa/param/route.h>
#include <unistd.h>

static struct spa_hook_list hooks;
static struct spa_param_info route = {.id = SPA_PARAM_Route, .flags = SPA_PARAM_INFO_READ};
static struct spa_device_info info = {
    .version = SPA_VERSION_DEVICE_INFO, .change_mask = SPA_DEVICE_CHANGE_MASK_PARAMS,
    .params = &route, .n_params = 1,
};
static char connector = 'L';

static int listen_card(void *object, struct spa_hook *hook, const struct spa_device_events *events, void *data)
{
    (void)object;
    spa_hook_list_append(&hooks, hook, events, data);
    if (events->info) events->info(data, &info);
    return 0;
}

static int sync_card(void *object, int seq)
{
    (void)object;
    spa_device_emit_result(&hooks, seq, 0, 0, NULL);
    return 0;
}

static int enumerate(void *object, int seq, uint32_t id, uint32_t index, uint32_t max, const struct spa_pod *filter)
{
    (void)object;
    (void)filter;
    if (id != SPA_PARAM_Route) return -ENOENT;
    if (connector == '-' || index || !max) return 0;
    uint64_t buf[64];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    struct spa_result_device_params r = {.id = id, .next = 1};
    r.param = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamRoute, id,
        SPA_PARAM_ROUTE_index, SPA_POD_Int(connector == 'L' ? 0 : 1),
        SPA_PARAM_ROUTE_direction, SPA_POD_Id(SPA_DIRECTION_OUTPUT), SPA_PARAM_ROUTE_device, SPA_POD_Int(5),
        SPA_PARAM_ROUTE_name, SPA_POD_String(connector == 'L' ? "lineout" : "headphones"),
        SPA_PARAM_ROUTE_description, SPA_POD_String(connector == 'L' ? "Line Out" : "Headphones"));
    assert(r.param);
    spa_device_emit_result(&hooks, seq, 0, SPA_RESULT_TYPE_DEVICE_PARAMS, &r);
    return 0;
}

static void update(void *data, int fd, uint32_t mask)
{
    (void)mask;
    if (read(fd, &connector, 1) != 1) {
        pw_main_loop_quit(data);
        return;
    }
    route.flags ^= SPA_PARAM_INFO_SERIAL;
    spa_device_emit_info(&hooks, &info);
}

int main(void)
{
    static const struct spa_device_methods methods = {
        .version = SPA_VERSION_DEVICE_METHODS, .add_listener = listen_card, .enum_params = enumerate, .sync = sync_card,
    };
    static const struct spa_dict_item props[] = {
        {PW_KEY_MEDIA_CLASS, "Audio/Device"}, {PW_KEY_DEVICE_NAME, "test.card"},
        {PW_KEY_DEVICE_API, "alsa"}, {PW_KEY_DEVICE_BUS, "pci"}, {PW_KEY_DEVICE_BUS_PATH, "pci-test"},
        {PW_KEY_DEVICE_VENDOR_ID, "0x1234"}, {PW_KEY_DEVICE_PRODUCT_ID, "0x5678"},
    };
    pw_init(NULL, NULL);
    spa_hook_list_init(&hooks);
    struct spa_device card = {SPA_INTERFACE_INIT(SPA_TYPE_INTERFACE_Device, SPA_VERSION_DEVICE, &methods, &hooks)};
    struct pw_main_loop *loop = pw_main_loop_new(NULL);
    struct pw_loop *l = pw_main_loop_get_loop(loop);
    struct pw_context *context = pw_context_new(l, NULL, 0);
    struct pw_core *core = pw_context_connect(context, NULL, 0);
    assert(core && pw_core_export(core, SPA_TYPE_INTERFACE_Device, &SPA_DICT_INIT_ARRAY(props), &card, 0));
    assert(pw_loop_add_io(l, STDIN_FILENO, SPA_IO_IN, false, update, loop));
    assert(pw_main_loop_run(loop) == 0);
    pw_context_destroy(context);
    pw_main_loop_destroy(loop);
    pw_deinit();
    return 0;
}
