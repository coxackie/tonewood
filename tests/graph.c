/* Private PipeWire graph snapshots and session fixtures. */
#include "graph.h"
#include <inttypes.h>
#include <sys/stat.h>

static Json *parse(const char *data, enum json_type type)
{
    struct json_tokener *tok = json_tokener_new();
    assert(tok);
    json_tokener_set_flags(tok, JSON_TOKENER_STRICT);
    Json *obj = json_tokener_parse_ex(tok, data, -1);
    enum json_tokener_error error = json_tokener_get_error(tok);
    if (error != json_tokener_success || !json_object_is_type(obj, type))
        g_error("Expected JSON %s at byte %zu: %s", json_type_to_name(type),
                json_tokener_get_parse_end(tok), json_tokener_error_desc(error));
    json_tokener_free(tok);
    return obj;
}

Json *graph(void)
{
    g_autofree char *dump = RUN("pw-dump");
    Json *g = parse(dump, json_type_array);
    g_autoptr(GHashTable) names = g_hash_table_new(g_str_hash, g_str_equal);
    EACH_OBJECT(g, obj) {
        if (!kind(obj, "Node")) continue;
        const char *name = text(obj, "/info/props/node.name");
        assert(name && *name);
        if (!g_hash_table_add(names, (char *)name)) g_error("Duplicate node: %s", name);
    }
    return g;
}

Json *at(Json *obj, const char *pointer)
{
    Json *value;
    return obj && !json_pointer_get(obj, pointer, &value) ? value : NULL;
}

const char *text(Json *obj, const char *pointer)
{
    return json_object_get_string(at(obj, pointer));
}

static int64_t integer(const char *s, const char *field)
{
    gint64 value;
    if (!s || !g_ascii_string_to_signed(s, 10, G_MININT64, G_MAXINT64, &value, NULL))
        g_error("Expected integer for %s, got %s", field, s ? s : "(missing)");
    return value;
}

int64_t number(Json *obj, const char *pointer)
{
    /* Some PipeWire properties are decimal strings rather than JSON numbers. */
    Json *value = at(obj, pointer);
    if (json_object_is_type(value, json_type_int)) return json_object_get_int64(value);
    return integer(json_object_get_string(value), pointer);
}

bool kind(Json *obj, const char *type)
{
    static const char prefix[] = "PipeWire:Interface:";
    const char *s = text(obj, "/type");
    return s && g_str_has_prefix(s, prefix) && !strcmp(s + sizeof(prefix) - 1, type);
}

static int identifier(Json *obj, const char *pointer)
{
    int64_t value = number(obj, pointer);
    assert(value >= 0 && value <= G_MAXINT);
    return value;
}

int id_of(Json *obj)
{
    return identifier(obj, "/id");
}

int64_t serial(Json *obj)
{
    return number(obj, "/info/props/object.serial");
}

Json *object_id(Json *g, int id)
{
    EACH_OBJECT(g, obj)
        if (id_of(obj) == id) return obj;
    return NULL;
}

Json *node(Json *g, const char *name)
{
    EACH_OBJECT(g, obj)
        if (kind(obj, "Node") && !g_strcmp0(text(obj, "/info/props/node.name"), name)) return obj;
    return NULL;
}

unsigned cookie(Json *g)
{
    EACH_OBJECT(g, obj)
        if (kind(obj, "Core")) return (uint32_t)number(obj, "/info/cookie");
    g_error("Missing PipeWire core");
}

const char *default_output(Json *g)
{
    EACH_OBJECT(g, obj) {
        if (!kind(obj, "Metadata") || g_strcmp0(text(obj, "/props/metadata.name"), "default")) continue;
        Json *items = at(obj, "/metadata");
        if (!items) continue;
        EACH_OBJECT(items, item)
            if (!number(item, "/subject") && !g_strcmp0(text(item, "/key"), "default.audio.sink"))
                return text(item, "/value/name");
    }
    return NULL;
}

Json *param(Json *node, const char *name)
{
    Json *props = at(node, "/info/params/Props"), *result = NULL;
    if (!props) return NULL;
    EACH_OBJECT(props, prop) {
        Json *params = at(prop, "/params");
        if (!params) continue;
        size_t n = json_object_array_length(params);
        assert(n % 2 == 0);
        for (size_t i = 0; i < n; i += 2)
            if (!g_strcmp0(json_object_get_string(json_object_array_get_idx(params, i)), name))
                result = json_object_array_get_idx(params, i + 1);
    }
    return result;
}

static const char *endpoint(Json *g, Json *link, const char *pointer)
{
    Json *peer = object_id(g, identifier(link, pointer));
    assert(kind(peer, "Node"));
    return text(peer, "/info/props/node.name");
}

int links(Json *g, const char *src, const char *dst)
{
    int count = 0;
    EACH_OBJECT(g, link)
        if (kind(link, "Link") && (!src || !strcmp(src, endpoint(g, link, "/info/output-node-id"))) &&
            (!dst || !strcmp(dst, endpoint(g, link, "/info/input-node-id")))) count++;
    return count;
}

char *link_signature(Json *g)
{
    g_autoptr(GPtrArray) rows = g_ptr_array_new_with_free_func(g_free);
    EACH_OBJECT(g, link) {
        if (!kind(link, "Link")) continue;
        const char *src = endpoint(g, link, "/info/output-node-id");
        const char *dst = endpoint(g, link, "/info/input-node-id");
        g_ptr_array_add(rows, g_strdup_printf("%s\t%s\t%" PRId64, src, dst, serial(link)));
    }
    g_ptr_array_sort_values(rows, (GCompareFunc)g_strcmp0);
    g_ptr_array_add(rows, NULL);
    return g_strjoinv("\n", (char **)rows->pdata);
}

char *current_links(void)
{
    g_autoptr(Json) g = graph();
    return link_signature(g);
}

static const char *port_channel(Json *port, int owner, const char *dir)
{
    if (!kind(port, "Port") || number(port, "/info/props/node.id") != owner ||
        g_strcmp0(text(port, "/info/props/port.direction"), dir)) return NULL;
    return text(port, "/info/props/audio.channel");
}

bool stereo(Json *g, const char *src, const char *dst)
{
    Json *from = node(g, src), *to = node(g, dst);
    if (!from || !to) return false;
    int out = id_of(from), in = id_of(to);
    bool left = false, right = false;
    EACH_OBJECT(g, link) {
        if (!kind(link, "Link") || number(link, "/info/output-node-id") != out) continue;
        if (number(link, "/info/input-node-id") != in) return false;
        Json *a = object_id(g, identifier(link, "/info/output-port-id"));
        Json *b = object_id(g, identifier(link, "/info/input-port-id"));
        const char *ch = port_channel(a, out, "out");
        if (!ch || g_strcmp0(ch, port_channel(b, in, "in"))) return false;
        if (!strcmp(ch, "FL") && !left) left = true;
        else if (!strcmp(ch, "FR") && !right) right = true;
        else return false;
    }
    return left && right;
}

bool running(Json *g, const char *name)
{
    return !g_strcmp0(text(node(g, name), "/info/state"), "running");
}

int port_id(Json *g, const char *name, const char *dir, const char *channel, bool monitor)
{
    Json *owner = node(g, name);
    if (!owner) return -1;
    int id = id_of(owner), found = -1;
    EACH_OBJECT(g, port) {
        if (g_strcmp0(port_channel(port, id, dir), channel) ||
            json_object_get_boolean(at(port, "/info/props/port.monitor")) != monitor) continue;
        assert(found < 0);
        found = id_of(port);
    }
    return found;
}

void link_ports(int out, int in)
{
    assert(out > 0 && in > 0);
    g_autofree char *a = g_strdup_printf("%d", out), *b = g_strdup_printf("%d", in);
    DO("pw-link", a, b);
}

static bool find_node(const char *name, Device *device)
{
    g_autoptr(Json) g = graph();
    Json *n = node(g, name);
    if (n && device) *device = (Device){ id_of(n), serial(n) };
    return n != NULL;
}

Device add_sink(const char *name, int priority, const char *props)
{
    g_autofree char *args = g_strdup_printf(
        "{ factory.name = support.null-audio-sink media.class = Audio/Sink "
        "node.name = %s priority.session = %d audio.position = [ FL FR ] %s "
        "object.linger = true state.restore-props = false }",
        name, priority, props ? props : "node.virtual = true");
    DO("pw-cli", "create-node", "adapter", args);
    Device d;
    WAIT(3, find_node(name, &d));
    return d;
}

void select_sink(Device device)
{
    assert(device.id > 0);
    g_autofree char *id = g_strdup_printf("%d", device.id);
    g_auto(Result) r = command(ARGS("wpctl", "set-default", id), 4);
    if (r.status) g_error("wpctl set-default %s: status %d: %s", id, r.status, r.err);
    char *rest = r.err, *line;
    while ((line = strsep(&rest, "\n")))
        if (*line && !strstr(line, "mod.rt")) g_print("wpctl: %s\n", line);
}

void destroy_id(int id)
{
    assert(id > 0);
    g_autofree char *key = g_strdup_printf("%d", id);
    DO("pw-cli", "destroy", key);
}

bool has_node(const char *name)
{
    return find_node(name, NULL);
}

bool is_default(const char *name)
{
    g_autoptr(Json) g = graph();
    return !g_strcmp0(default_output(g), name);
}

bool is_routed(void)
{
    g_autoptr(Json) g = graph();
    return links(g, NULL, NULL) == 2 && stereo(g, OUT, SINK);
}

pid_t host_pid(void)
{
    g_autoptr(Json) g = graph();
    int id = identifier(node(g, EFFECT), "/info/props/client.id");
    assert(number(node(g, OUT), "/info/props/client.id") == id);
    Json *client = object_id(g, id);
    assert(kind(client, "Client"));
    pid_t pid = identifier(client, "/info/props/pipewire.sec.pid");
    assert(pid > 1);
    g_autofree char *exe = g_strdup_printf("/proc/%d/exe", pid);
    struct stat peer, expected;
    if (stat(exe, &peer) || stat(engine, &expected) ||
        peer.st_dev != expected.st_dev || peer.st_ino != expected.st_ino)
        g_error("%s does not identify %s", exe, engine);
    return pid;
}

char *destination(void)
{
    g_autoptr(Json) g = graph();
    char *key = g_strdup_printf("%u:%" PRId64, cookie(g), serial(node(g, SINK)));
    g_autofree char *expected = g_strconcat(key, "\t" SINK, NULL);
    g_autofree char *list = ctl("list");
    EQ(list, expected);
    return key;
}

/* Only the services use the fixed fixture directory. Tests may redirect the
 * controller's XDG paths independently, including across service restarts. */
#define CONFIG "/tmp/.config"
#define PW_DIR CONFIG "/pipewire/pipewire.conf.d"

pid_t start_server(int rate)
{
    assert(rate > 0 && !g_mkdir_with_parents(PW_DIR, 0700));
    g_autofree char *conf = g_strdup_printf(
        "context.properties = { core.name = phase1 module.rt = false "
        "default.clock.rate = %d default.clock.allowed-rates = [ %d ] "
        "default.clock.quantum = 512 }", rate, rate);
    write_text(PW_DIR "/test.conf", conf);
    pid_t server = START("env", "XDG_CONFIG_HOME=" CONFIG, "pipewire");
    struct stat st;
    WAIT(3, !stat("/run/phase1/phase1", &st) && S_ISSOCK(st.st_mode));
    return server;
}

static bool policy_ready(void)
{
    g_autofree char *metadata = RUN("pw-cli", "ls", "Metadata");
    return strstr(metadata, "sm-objects") != NULL;
}

pid_t start_policy(void)
{
    pid_t policy = START("env", "XDG_CONFIG_HOME=" CONFIG, "wireplumber", "-p", "test");
    WAIT(3, policy_ready());
    return policy;
}

void check_clean(void)
{
    g_autoptr(Json) g = graph();
    int count = 0;
    EACH_OBJECT(g, obj)
        if (kind(obj, "Node")) count++;
    assert(count == 3 && node(g, SINK) && node(g, "Dummy-Driver") && node(g, "Freewheel-Driver"));
    assert(!links(g, NULL, NULL));
    EQ(default_output(g), SINK);
}

Session session(int rate)
{
    Session s;
    s.server = start_server(rate);
    s.policy = start_policy();
    add_sink(SINK, 1000, NULL);
    WAIT(3, is_default(SINK));
    return s;
}

void end_session(Session s)
{
    check_clean();
    g_autoptr(GError) error = NULL;
    g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, &error);
    if (dir) {
        const char *entry = g_dir_read_name(dir);
        if (entry) g_error("Leftover runtime entry: %s", entry);
    } else if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
        g_error("%s", error->message);
    }
    stop(s.policy);
    stop(s.server);
}

char *activate(void)
{
    g_autofree char *key = destination();
    return ctl("activate", "--device", key);
}

void deactivate(const char *route)
{
    apply(route, "deactivate");
    check_clean();
}

void force_clock(const char *key, int value)
{
    g_autofree char *name = g_strconcat("clock.force-", key, NULL);
    g_autofree char *arg = g_strdup_printf("%d", value);
    DO("pw-metadata", "-n", "settings", "0", name, arg);
}

void driver(int rate, int quantum)
{
    /* The initial snapshot can precede the first profiler event. */
    g_autofree char *top = RUN("pw-top", "-b", "-n", "2");
    char *rest = g_strrstr(top, "QUANT"), *line;
    assert(rest);
    int drivers = 0;
    int64_t max_errors = 0;
    while ((line = strsep(&rest, "\n"))) {
        if (!g_str_has_prefix(line, "R ")) continue;
        g_auto(GStrv) row = g_regex_split_simple("\\s+", g_strchomp(line), 0, 0);
        unsigned n = g_strv_length(row);
        assert(n >= 10);
        int64_t errors = integer(row[8], "ERR");
        max_errors = MAX(max_errors, errors);
        if (!strcmp(row[n-2], "+") || !strcmp(row[n-2], "=")) continue;
        drivers++;
        g_assert_cmpint(integer(row[2], "QUANT"), ==, quantum);
        g_assert_cmpint(integer(row[3], "RATE"), ==, rate);
    }
    g_assert_cmpint(drivers, ==, 1);
    g_print("  %d Hz / %d frames; max ERR %" PRId64 "\n", rate, quantum, max_errors);
}

void change_slots(const char *params_json)
{
    g_autoptr(Json) params = parse(params_json, json_type_array);
    assert(json_object_array_length(params) % 2 == 0);
    g_autoptr(Json) g = graph();
    g_autofree char *id = g_strdup_printf("%d", id_of(node(g, EFFECT)));
    g_autofree char *props = g_strdup_printf("{\"params\":%s}", params_json);
    DO("pw-cli", "set-param", id, "Props", props);
}

void change_graph(int slot, const char *graph_json)
{
    /* Props carries a graph as a JSON string, but removal as a literal null. */
    g_autoptr(Json) value = NULL;
    if (graph_json) {
        g_autoptr(Json) stage = parse(graph_json, json_type_object);
        g_autofree char *wrapped = at(stage, "/nodes") ? NULL :
            g_strdup_printf("{\"nodes\":[%s]}", graph_json);
        value = json_object_new_string(wrapped ? wrapped : graph_json);
        assert(value);
    }
    g_autofree char *params = g_strdup_printf("[\"audioconvert.filter-graph.%d\",%s]", slot,
        value ? json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE) : "null");
    change_slots(params);
}
