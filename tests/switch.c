#include "switch.h"
#include <glob.h>
#include <inttypes.h>
#include <sys/wait.h>

static bool connect_monitors(void)
{
    g_autoptr(Json) g = graph();
    const char *channels[] = {"FL", "FR", "RL", "RR"};
    int out[4], in[4];
    for (int i = 0; i < 4; ++i) {
        out[i] = port_id(g, i < 2 ? SINK : SPARE, "out", channels[i % 2], true);
        in[i] = port_id(g, REC, "in", channels[i], false);
        if (out[i] < 0 || in[i] < 0) return false;
    }
    for (int i = 0; i < 4; ++i) link_ports(out[i], in[i]);
    return true;
}

static bool monitoring(void)
{
    g_autoptr(Json) g = graph();
    return links(g, NULL, REC) == 4 && links(g, SINK, REC) == 2 && links(g, SPARE, REC) == 2;
}

pid_t monitor(void)
{
    pid_t rec = start_cmd(NULL, "capture.raw", ARGS("pw-cat", "-r", "--target", "0", "--raw",
        "--format", "f32", "--rate", "48000", "--channels", "4", "--channel-map", "FL,FR,RL,RR",
        "--latency", "512", "-P", "{ node.name = " REC " stream.capture.sink = true stream.dont-remix = true }", "-"));
    WAIT(3, connect_monitors());
    WAIT(3, monitoring());
    return rec;
}

void detached(void)
{
    g_autoptr(Json) g = graph();
    assert(!links(g, OUT, NULL));
}

static int kib(const char *data, const char *field)
{
    const char *p = strstr(data, field);
    int n;
    if (!p || sscanf(p + strlen(field), "%d", &n) != 1 || n < 0)
        g_error("Missing or invalid smaps field: %s", field);
    return n;
}

static Footprint rollup(pid_t pid, int *rss)
{
    g_autofree char *path = g_strdup_printf("/proc/%d/smaps_rollup", pid);
    g_autofree char *data = read_text(path);
    if (rss) *rss = kib(data, "\nRss:");
    return (Footprint){
        .private = kib(data, "\nPrivate_Clean:") + kib(data, "\nPrivate_Dirty:"),
        .pss = kib(data, "\nPss:"), .anon = kib(data, "\nPss_Anon:"), .shared = kib(data, "\nPss_Shmem:")
    };
}

Footprint footprint(pid_t pid)
{
    Footprint f = rollup(pid, NULL);
    g_autofree char *path = g_strdup_printf("/proc/%d/fd", pid);
    g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
    assert(dir);
    while (g_dir_read_name(dir)) ++f.fds;
    return f;
}

int dirty_heap(pid_t pid)
{
    g_autofree char *path = g_strdup_printf("/proc/%d/smaps", pid);
    g_autofree char *data = read_text(path);
    char *rest = data, *line;
    bool heap = false;
    int dirty = 0;
    while ((line = strsep(&rest, "\n"))) {
        unsigned long lo, hi;
        if (sscanf(line, "%lx-%lx", &lo, &hi) == 2) heap = g_str_has_suffix(line, "[heap]");
        else if (heap && g_str_has_prefix(line, "Private_Dirty:")) dirty += kib(line, "Private_Dirty:");
    }
    return dirty;
}

static void report_memory(const pid_t *pids, int count)
{
    int rss = 0, pss = 0, private = 0;
    for (int i = 0; i < count; ++i) {
        int resident;
        Footprint f = rollup(pids[i], &resident);
        rss += resident;
        pss += f.pss;
        private += f.private;
    }
    printf("  Combined RSS/PSS/private: %d/%d/%d KiB\n", rss, pss, private);
}

/* A retiring thread takes its scheduler history with it. Compare sorted PID/TID
 * paths, not thread counts or mutable names. */
static char *threads(const pid_t *pids, int count)
{
    glob_t tasks = {0};
    for (int i = 0; i < count; ++i) {
        g_autofree char *pattern = g_strdup_printf("/proc/%d/task/*/comm", pids[i]);
        assert(!glob(pattern, GLOB_ERR | (i ? GLOB_APPEND : 0), NULL, &tasks));
    }
    char *set = g_strjoinv(" ", tasks.gl_pathv);
    globfree(&tasks);
    return set;
}

void sample_load(const char *label, Session services, pid_t host, int seconds)
{
    const pid_t pids[] = {services.server, services.policy, host};
    enum { N = G_N_ELEMENTS(pids) };
    Schedule before[N], delta[N], total = {0};
    assert(seconds > 0);
    g_usleep(250000);
    g_autofree char *initial = threads(pids, N);
    for (int i = 0; i < N; ++i) before[i] = schedule(pids[i]);
    gint64 start = g_get_monotonic_time();
    g_usleep((gulong)seconds * G_USEC_PER_SEC);
    for (int i = 0; i < N; ++i) delta[i] = schedule(pids[i]);
    double us = g_get_monotonic_time() - start;
    assert(waitpid(services.server, NULL, WNOHANG) == 0);
    assert(waitpid(services.policy, NULL, WNOHANG) == 0);
    assert(!kill(host, 0));
    g_autofree char *final = threads(pids, N);
    EQ(initial, final);
    for (int i = 0; i < N; ++i) {
        delta[i].ns -= before[i].ns;
        delta[i].slices -= before[i].slices;
        assert(delta[i].ns >= 0 && delta[i].slices >= 0);
        total.ns += delta[i].ns;
        total.slices += delta[i].slices;
    }
    printf("  %s %.3fs: total %.3f ms/s, %" PRId64 " slices host %.3f ms/s, %" PRId64 " slices\n",
           label, us / 1e6, total.ns / us, total.slices, delta[N - 1].ns / us, delta[N - 1].slices);
    report_memory(pids, N);
    puts("  Host only:");
    report_memory(&host, 1);
}
