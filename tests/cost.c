#include "audio.h"
#include <glob.h>
#include <inttypes.h>

Schedule schedule(pid_t pid)
{
    g_autofree char *pattern = g_strdup_printf("/proc/%d/task/*/schedstat", pid);
    glob_t tasks = {0};
    assert(!glob(pattern, GLOB_NOSORT, NULL, &tasks));
    Schedule sum = {0};
    for (size_t i = 0; i < tasks.gl_pathc; ++i) {
        g_autofree char *line = read_text(tasks.gl_pathv[i]);
        int64_t ns, delay, slices;
        assert(sscanf(line, "%" SCNd64 " %" SCNd64 " %" SCNd64, &ns, &delay, &slices) == 3);
        sum.ns += ns;
        sum.slices += slices;
    }
    globfree(&tasks);
    assert(sum.ns > 0 && sum.slices > 0);
    return sum;
}

typedef struct { int rss, pss, private; } Memory;

static Memory memory(const pid_t *pids, int count)
{
    Memory m = {0};
    for (int i = 0; i < count; ++i) {
        g_autofree char *path = g_strdup_printf("/proc/%d/smaps_rollup", pids[i]);
        g_autofree char *data = read_text(path);
        char *rest = data, *line;
        while ((line = strsep(&rest, "\n"))) {
            int kib;
            if (sscanf(line, "Rss: %d", &kib) == 1) m.rss += kib;
            else if (sscanf(line, "Pss: %d", &kib) == 1) m.pss += kib;
            else if (sscanf(line, "Private_Clean: %d", &kib) == 1 ||
                     sscanf(line, "Private_Dirty: %d", &kib) == 1) m.private += kib;
        }
    }
    return m;
}

int private_kib(pid_t pid)
{
    return memory(&pid, 1).private;
}

static void print_memory(const char *label, Memory m)
{
    printf("  %s RSS/PSS/private: %d/%d/%d KiB\n", label, m.rss, m.pss, m.private);
}

static double median(const double v[3])
{
    return CLAMP(v[2], MIN(v[0], v[1]), MAX(v[0], v[1]));
}

void cpu(const pid_t *pids, int count)
{
    assert(count > 0);
    g_autofree int64_t *previous = g_new(int64_t, count);
    double host[3], combined[3];
    g_usleep(250000);
    for (int i = 0; i < count; ++i) previous[i] = schedule(pids[i]).ns;
    gint64 start = g_get_monotonic_time();
    for (int w = 0; w < 3; ++w) {
        g_usleep(G_USEC_PER_SEC);
        int64_t first = 0, total = 0;
        for (int i = 0; i < count; ++i) {
            int64_t ns = schedule(pids[i]).ns;
            assert(ns >= previous[i]);
            if (!i) first = ns - previous[i];
            total += ns - previous[i];
            previous[i] = ns;
        }
        gint64 now = g_get_monotonic_time();
        double us = now - start; /* ns per microsecond = ms per second */
        host[w] = first / us;
        combined[w] = total / us;
        start = now;
    }
    printf("  ms/s engine: [%.3f, %.3f, %.3f] median engine/combined: %.3f %.3f\n",
           host[0], host[1], host[2], median(host), median(combined));
    print_memory("Engine", memory(pids, 1));
}

static void check_idle(void)
{
    g_autoptr(Json) g = graph();
    EACH_OBJECT(g, obj) {
        if (!kind(obj, "Node")) continue;
        const char *name = text(obj, "/info/props/node.name");
        if (g_str_has_prefix(name, "test.") || !strcmp(name, EFFECT) || !strcmp(name, OUT))
            printf("  %s: %s\n", name, text(obj, "/info/state"));
    }
    Json *sink = node(g, SINK), *effect = node(g, EFFECT);
    assert(sink);
    EQ(text(sink, "/info/state"), "suspended");
    if (effect) {
        EQ(text(effect, "/info/state"), "suspended");
        Json *out = node(g, OUT);
        const char *state = out ? text(out, "/info/state") : NULL;
        assert(state && strcmp(state, "running"));
    }
}

static Schedule combined_schedule(const pid_t *pids, int count)
{
    Schedule sum = {0};
    for (int i = 0; i < count; ++i) {
        Schedule s = schedule(pids[i]);
        sum.ns += s.ns;
        sum.slices += s.slices;
    }
    return sum;
}

static void sample_cpu(const char *label, const pid_t *pids, int count, int seconds)
{
    g_usleep(250000); /* Let the last graph observer's activity settle. */
    Schedule before = combined_schedule(pids, count);
    gint64 start = g_get_monotonic_time();
    g_usleep((gulong)seconds * G_USEC_PER_SEC);
    Schedule after = combined_schedule(pids, count);
    double elapsed = (g_get_monotonic_time() - start) / 1e6;
    assert(after.ns >= before.ns && after.slices >= before.slices);
    printf("  %s: %.3f ms CPU, %" PRId64 " scheduled slices in %.3f s\n",
           label, (after.ns - before.ns) / 1e6, after.slices - before.slices, elapsed);
}

void playing_cost(pid_t host)
{
    sample_cpu("Playing", &host, 1, 5);
    print_memory("Engine", memory(&host, 1));
}

void idle(const pid_t *pids, int count, int seconds)
{
    assert(count > 0 && seconds > 0);
    g_usleep(5500000); /* Wait past the policy's five-second suspend timeout. */
    check_idle();
    sample_cpu("Idle", pids, count, seconds);
    print_memory("Combined", memory(pids, count));
}
