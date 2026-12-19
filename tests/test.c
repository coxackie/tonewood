/* Shared by the private integration tests, never linked into installed programs. */
#include "graph.h"
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/pidfd.h>
#include <sys/wait.h>

const char *controller = BIN "tonewoodctl", *engine = BIN "tonewood";
static bool isolated;

void test_init(void)
{
    g_autofree char *init = read_text("/proc/1/comm");
    g_autofree char *cwd = g_get_current_dir();
    EQ(init, "bwrap\n");
    EQ(cwd, "/tmp");
    EQ(getenv("HOME"), "/tmp");
    EQ(getenv("PIPEWIRE_RUNTIME_DIR"), "/run/phase1");
    EQ(getenv("PIPEWIRE_REMOTE"), "phase1");
    EQ(getenv("XDG_RUNTIME_DIR"), "/run/phase1");
    assert(access("/dev/snd", F_OK) < 0 && errno == ENOENT);
    isolated = true;
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *dir = ".config/wireplumber/wireplumber.conf.d";
    assert(!g_mkdir_with_parents(dir, 0700));
    write_text(".config/wireplumber/wireplumber.conf.d/test.conf",
               "wireplumber.profiles = { test = { inherits = [ policy ] "
               "support.client-context = required support.dbus = disabled "
               "support.system-dbus = disabled } }");
}

static char *read_file(const char *path, size_t *size)
{
    GError *error = NULL;
    char *data;
    if (!g_file_get_contents(path, &data, size, &error)) g_error("%s", error->message);
    return data;
}

char *read_text(const char *path)
{
    return read_file(path, NULL);
}

GBytes *read_bytes(const char *path)
{
    size_t size;
    char *data = read_file(path, &size);
    return g_bytes_new_take(data, size);
}

void write_text(const char *path, const char *text)
{
    /* Preserve the inode and permissions when simulating a damaged file. */
    FILE *f = fopen(path, "w");
    if (!f || fputs(text, f) < 0 || fclose(f))
        g_error("%s: %s", path, g_strerror(errno));
}

bool file_contains(const char *path, const char *part)
{
    g_autofree char *data = NULL;
    return g_file_get_contents(path, &data, NULL, NULL) && strstr(data, part);
}

unsigned file_count(const char *pattern)
{
    glob_t files = {0};
    int rc = glob(pattern, GLOB_NOSORT, NULL, &files);
    assert(!rc || rc == GLOB_NOMATCH);
    unsigned count = files.gl_pathc;
    globfree(&files);
    return count;
}

char *one_file(const char *pattern)
{
    glob_t files = {0};
    if (glob(pattern, 0, NULL, &files) || files.gl_pathc != 1)
        g_error("Expected one match for %s, got %zu", pattern, files.gl_pathc);
    char *path = g_strdup(files.gl_pathv[0]);
    globfree(&files);
    return path;
}

pid_t spawn_fds(int in, int out, int err, const char *const argv[])
{
    assert(isolated);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid) return pid;
    if (in < 0) in = open("/dev/null", O_RDONLY);
    int log = -1;
    if (out < 0 || err < 0)
        log = open("/tmp/session.log", O_CREAT | O_APPEND | O_WRONLY, 0600);
    if (dup2(in, 0) < 0 || dup2(out < 0 ? log : out, 1) < 0 ||
        dup2(err < 0 ? log : err, 2) < 0 || close_range(3, ~0u, 0))
        _exit(126);
    execvp(argv[0], (char *const *)argv);
    _exit(127);
}

pid_t start_cmd(const char *input, const char *output, const char *const argv[])
{
    int in = input ? open(input, O_RDONLY) : -1;
    int out = output ? open(output, O_CREAT | O_TRUNC | O_WRONLY, 0600) : -1;
    assert((!input || in >= 0) && (!output || out >= 0));
    pid_t pid = spawn_fds(in, out, -1, argv);
    if (input) close(in);
    if (output) close(out);
    return pid;
}

int finish(pid_t pid, int seconds)
{
    struct pollfd p = { .fd = pidfd_open(pid, 0), .events = POLLIN };
    assert(p.fd >= 0);
    gint64 end = g_get_monotonic_time() + seconds * G_USEC_PER_SEC;
    int rc, status;
    do {
        gint64 left = end - g_get_monotonic_time();
        rc = poll(&p, 1, MAX(0, (left + 999) / 1000));
    } while (rc < 0 && errno == EINTR);
    if (rc != 1) {
        kill(pid, SIGKILL);
        g_error("child %d failed to exit within %d s", pid, seconds);
    }
    close(p.fd);
    assert(waitpid(pid, &status, 0) == pid);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
}

void stop(pid_t pid)
{
    assert(pid > 0 && !kill(pid, SIGTERM));
    int status = finish(pid, 3);
    assert(status >= 0 || status == -SIGTERM);
}

void result_clear(Result *r)
{
    g_free(r->out);
    g_free(r->err);
}

/* Separate anonymous files avoid pipe-buffer deadlocks on large pw-dump replies. */
static char *contents(FILE *f)
{
    long len = ftell(f);
    assert(len >= 0);
    rewind(f);
    char *data = g_malloc(len + 1);
    assert(fread(data, 1, len, f) == (size_t)len);
    data[len] = 0;
    fclose(f);
    return data;
}

Result command(const char *const argv[], int seconds)
{
    FILE *out = tmpfile(), *err = tmpfile();
    assert(out && err);
    int status = finish(spawn_fds(-1, fileno(out), fileno(err), argv), seconds);
    return (Result){ status, contents(out), contents(err) };
}

static char *checked(const char *const argv[], int seconds, int status, const char *warning)
{
    g_auto(Result) r = command(argv, seconds);
    if (r.status != status || (warning && !strstr(r.err, warning))) {
        g_autofree char *cmd = g_strjoinv(" ", (char **)argv);
        g_error("%s: status %d, expected %d%s%s\n%s%s", cmd, r.status, status,
                warning ? ", expected warning: " : "", warning ? warning : "", r.out, r.err);
    }
    return g_steal_pointer(&r.out);
}

char *run_cmd(const char *const argv[])
{
    return checked(argv, 4, 0, NULL);
}

char *control(const char *const argv[], int status, const char *warning)
{
    char *out = checked(argv, 9, status, warning);
    return g_strchomp(out);
}

void check_match(const char *const argv[], int mask, const char *extra)
{
    g_autofree char *report = control(argv, 0, NULL);
    g_autofree char *needle = g_strdup_printf("observed=%d unknown=0 check=matched", mask);
    if (!strstr(report, needle) || (extra && !strstr(report, extra)))
        g_error("Expected %s %s in %s", needle, extra ? extra : "", report);
}

void interrupt_edit(const char *route, const char *action, const char *value)
{
    g_autoptr(GBytes) before = read_bytes(RUNTIME "/selection");
    pid_t pid = START(BIN "interrupt", route, action, value);
    g_autofree char *path = g_strdup_printf("/proc/%d/status", pid);
    WAIT(3, file_contains(path, "State:\tT"));
    assert(!kill(pid, SIGKILL) && finish(pid, 2) == -SIGKILL);
    g_autoptr(GBytes) after = read_bytes(RUNTIME "/selection");
    assert(g_bytes_equal(before, after));
    g_autofree char *report = ctl("status");
    assert(strstr(report, "recovery=required"));
    reject(NULL, route, "trim", "off");
}

static bool processing(void)
{
    g_autoptr(Json) g = graph();
    return running(g, EFFECT);
}

pid_t busy_player(void)
{
    assert(!finish(start_cmd(NULL, "long.raw", ARGS(BIN "continuity", "generate", "2880000")), 4));
    pid_t pid = start_cmd("long.raw", NULL, ARGS("pw-cat", "-p", "--raw", "--format", "f32",
                          "--rate", "48000", "--channels", "2", "-P", "{ node.name = test.play }", "-"));
    WAIT(3, processing());
    return pid;
}

void snapshot_free(Snapshot *s)
{
    g_hash_table_unref(s->fields);
    g_hash_table_unref(s->outputs);
    g_ptr_array_unref(s->presets);
    g_free(s);
}

const char *field(const Snapshot *s, const char *key)
{
    return g_hash_table_lookup(s->fields, key);
}

static Snapshot *parse_snapshot(char *raw)
{
    assert(g_utf8_validate(raw, -1, NULL) && g_str_has_suffix(raw, "\n"));
    for (const char *p = raw; *p; p = g_utf8_next_char(p))
        assert(*p == '\n' || *p == '\t' || g_unichar_isprint(g_utf8_get_char(p)));
    Snapshot *s = g_new0(Snapshot, 1);
    s->fields = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    s->outputs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    s->presets = g_ptr_array_new_with_free_func(g_free);
    while (*raw) {
        char *line = strsep(&raw, "\n"), *key = strsep(&line, "\t");
        assert(*key && line);
        GHashTable *table = s->fields;
        if (!strcmp(key, "output")) {
            key = strsep(&line, "\t");
            assert(*key && line && line[strspn(line, " ")]);
            table = s->outputs;
        } else if (!strcmp(key, "preset")) {
            assert(*line && !strchr(line, '\t'));
            assert(!g_ptr_array_find_with_equal_func(s->presets, line, g_str_equal, NULL));
            g_ptr_array_add(s->presets, g_strdup(line));
            continue;
        }
        assert(!strchr(line, '\t') && g_hash_table_insert(table, g_strdup(key), g_strdup(line)));
    }
    EQ(field(s, "version"), "1");
    return s;
}

Snapshot *snapshot(void)
{
    g_autofree char *data = checked(ARGS(controller, "snapshot"), 9, 0, NULL);
    return parse_snapshot(data);
}

char *setting(const char *key)
{
    g_autoptr(Snapshot) s = snapshot();
    return g_strdup(field(s, key));
}

Snapshot *observed(const char *state, const char *target, const char *previous)
{
    gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    for (;;) {
        g_auto(Result) r = command(ARGS(controller, "snapshot"), 5);
        assert(r.status == 0 || r.status == 1);
        g_autoptr(Snapshot) s = r.status ? NULL : parse_snapshot(r.out);
        if (s && !g_strcmp0(field(s, "follow"), state) &&
            (!target || !g_strcmp0(field(s, "target"), target)) &&
            field(s, "binding") && g_strcmp0(field(s, "binding"), previous))
            return g_steal_pointer(&s);
        if (g_get_monotonic_time() >= end)
            g_error("Expected follow=%s, got %s", state, s ? field(s, "follow") : r.err);
        g_usleep(30000);
    }
}
