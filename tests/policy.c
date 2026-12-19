#include "policy.h"
#include <gio/gio.h>

pid_t private_bus(void)
{
    /* Only the disposable bubblewrap root lacks /etc. */
    g_autofree char *uuid = RUN("dbus-uuidgen");
    g_autofree char *account = g_strdup_printf("test:x:%u:%u::/tmp:/bin/sh\n", getuid(), getgid());
    if (g_mkdir("/etc", 0755))
        g_error("Creating private /etc: %s", g_strerror(errno));
    write_text("/etc/passwd", account);
    write_text("/etc/machine-id", uuid);

    pid_t bus = start_cmd(NULL, "bus.address", ARGS("dbus-daemon", "--session", "--nofork",
                                                    "--print-address=1"));
    WAIT(3, file_contains("bus.address", "\n"));
    g_autofree char *address = read_text("bus.address");
    g_strchomp(address);
    assert(g_str_has_prefix(address, "unix:") && g_dbus_is_address(address));
    assert(g_setenv("DBUS_SESSION_BUS_ADDRESS", address, TRUE));
    /* Include PipeWire's module-rt thread in shutdown tests, without a host bus. */
    assert(g_setenv("DBUS_SYSTEM_BUS_ADDRESS", address, TRUE));
    assert(g_setenv("GIO_USE_VFS", "local", TRUE));

    const char *path = ".config/wireplumber/wireplumber.conf.d/test.conf";
    g_autofree char *conf = read_text(path);
    g_autoptr(GString) profile = g_string_new(conf);
    assert(g_string_replace(profile, "support.dbus = disabled", "support.dbus = required", 0) == 1);
    write_text(path, profile->str);
    return bus;
}

static GDBusConnection *mpris;
static guint registration;
static int pauses;

static void release_player(void)
{
    g_dbus_connection_unregister_object(mpris, registration);
    g_clear_object(&mpris);
}

static void player_call(GDBusConnection *connection, const char *sender, const char *path,
                        const char *interface, const char *method, GVariant *params,
                        GDBusMethodInvocation *invocation, gpointer data)
{
    (void)connection;
    (void)sender;
    (void)path;
    (void)interface;
    (void)params;
    (void)data;
    EQ(method, "Pause");
    pauses++;
    g_dbus_method_invocation_return_value(invocation, NULL);
}

static guint bus_call(const char *method, GVariant *args)
{
    GError *error = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_sync(
        mpris, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        method, args, G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &error);
    g_assert_no_error(error);
    guint value;
    g_variant_get(reply, "(u)", &value);
    return value;
}

void mpris_player(void)
{
    static const GDBusInterfaceVTable vtable = { .method_call = player_call };
    const char *name = "org.mpris.MediaPlayer2.Probe";
    GError *error = NULL;
    assert(!mpris);
    mpris = g_dbus_connection_new_for_address_sync(
        g_getenv("DBUS_SESSION_BUS_ADDRESS"), G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
        G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL, &error);
    g_assert_no_error(error);
    g_autoptr(GDBusNodeInfo) info = g_dbus_node_info_new_for_xml(
        "<node><interface name='org.mpris.MediaPlayer2.Player'>"
        "<method name='Pause'/></interface></node>", &error);
    g_assert_no_error(error);
    registration = g_dbus_connection_register_object(mpris, "/org/mpris/MediaPlayer2",
        info->interfaces[0], &vtable, NULL, NULL, &error);
    g_assert_no_error(error);
    assert(registration && !atexit(release_player));

    /* WirePlumber matches pw-cat's parent PID. Own the name before starting it. */
    guint flags = G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE;
    g_assert_cmpuint(bus_call("RequestName", g_variant_new("(su)", name, flags)), ==, 1);
    g_assert_cmpuint(bus_call("GetConnectionUnixProcessID", g_variant_new("(s)", name)), ==, getpid());
}

int pause_count(void)
{
    while (g_main_context_iteration(NULL, FALSE))
        ;
    return pauses;
}

void pair(Device *a, Device *b)
{
    *a = add_sink(SINK, 1000, NULL);
    *b = add_sink(SPARE, 500, NULL);
    select_sink(*a);
    WAIT(3, is_default(SINK));
}

static bool path_ready(const char *name, bool filtered, Path *path)
{
    if (mpris) pause_count();
    g_autoptr(Json) g = graph();
    const char *target = filtered ? EFFECT : name;
    if (g_strcmp0(default_output(g), name) || (filtered && !stereo(g, OUT, name)) ||
        !stereo(g, PLAY, target) || !running(g, PLAY) || !running(g, target) || !running(g, name))
        return false;

    Json *play = node(g, PLAY), *out = node(g, OUT);
    int64_t incoming[2];
    int count = 0;
    EACH_OBJECT(g, link) {
        if (!kind(link, "Link")) continue;
        int src = number(link, "/info/output-node-id");
        if (src != id_of(play) && (!out || src != id_of(out))) continue;
        if (g_strcmp0(text(link, "/info/state"), "active")) return false;
        if (src == id_of(play)) {
            assert(count < 2);
            incoming[count++] = serial(link);
        }
    }
    /* Compare the player's link set independently of pw-dump enumeration order. */
    assert(count == 2 && incoming[0] != incoming[1]);
    *path = (Path){ serial(play), serial(node(g, target)),
                    { MIN(incoming[0], incoming[1]), MAX(incoming[0], incoming[1]) } };
    return true;
}

Path active_path(const char *name, bool filtered)
{
    Path path;
    WAIT(5, path_ready(name, filtered, &path));
    return path;
}

#define CAT "pw-cat", "-p", "--raw", "--rate", "48000", "--format", "f32", "--channels", "2", \
            "--channel-map", "FL,FR", "--latency", "512"

pid_t play_stream(const char *name, const char *target, const char *input)
{
    g_autofree char *props = g_strdup_printf("{ node.name = %s state.restore-target = false }", name);
    return start_cmd(input ? input : "/dev/zero", NULL,
                     target && *target ? ARGS(CAT, "--target", target, "-P", props, "-")
                                       : ARGS(CAT, "-P", props, "-"));
}
