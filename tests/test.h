#pragma once

#include <assert.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BIN "./build/"
#define RUNTIME "/run/phase1/tonewood"
#define PRESETS "/tmp/.config/tonewood/presets"
#define ROOM "/tmp/Stereo room.irs"
#define BANDS "pk:1300:6:1,pk:4100:-3:1.4,pk:8500:2:0.8"
#define GRAPHIC "pk:31.25:1.5:1.4142135623730951,pk:62.5:2:1.4142135623730951,pk:125:1:1.4142135623730951,pk:250:-0.5:1.4142135623730951,pk:500:-1:1.4142135623730951,pk:1000:2:1.4142135623730951,pk:2000:-0.5:1.4142135623730951,pk:4000:1:1.4142135623730951,pk:8000:1.5:1.4142135623730951,pk:16000:-3:1.4142135623730951"
#define ARGS(...) ((const char *const[]){__VA_ARGS__, NULL})
#define EQ(a,b) g_assert_cmpstr((a), ==, (b))
#define WAIT(seconds, condition) do { \
    gint64 deadline_ = g_get_monotonic_time() + (seconds) * G_USEC_PER_SEC; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline_) \
            g_error("%s:%d: timed out waiting for %s", __FILE__, __LINE__, #condition); \
        g_usleep(30000); \
    } \
} while (0)

void test_init(void);
char *read_text(const char *path);
GBytes *read_bytes(const char *path);
void write_text(const char *path, const char *text);
bool file_contains(const char *path, const char *part);
unsigned file_count(const char *pattern);
char *one_file(const char *pattern);

/* All children belong to the private PID namespace. -1 selects /dev/null for
 * input, session.log for output or errors. Return status is negative on signal. */
pid_t spawn_fds(int in, int out, int err, const char *const argv[]);
pid_t start_cmd(const char *input, const char *output, const char *const argv[]);
#define START(...) start_cmd(NULL, NULL, ARGS(__VA_ARGS__))
int finish(pid_t pid, int seconds);
void stop(pid_t pid);
typedef struct { int status; char *out, *err; } Result;
void result_clear(Result *r);
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(Result, result_clear)
Result command(const char *const argv[], int seconds);
/* Results are caller-owned (g_autofree). Only ctl() strips the trailing newline. */
char *run_cmd(const char *const argv[]);
#define RUN(...) run_cmd(ARGS(__VA_ARGS__))
#define DO(...) g_free(RUN(__VA_ARGS__))
extern const char *controller, *engine;
char *control(const char *const argv[], int status, const char *warning);
#define ctl(...) control(ARGS(controller, __VA_ARGS__), 0, NULL)
#define apply(...) g_free(ctl(__VA_ARGS__))
#define reject(warning, ...) g_free(control(ARGS(controller, __VA_ARGS__), 1, (warning)))
#define matched(route, mask, ...) check_match(ARGS(controller, route, __VA_ARGS__), mask, NULL)
void check_match(const char *const argv[], int mask, const char *extra);
void interrupt_edit(const char *route, const char *action, const char *value);
pid_t busy_player(void);

typedef struct {
    GHashTable *fields, *outputs; /* string → string */
    GPtrArray *presets;           /* strings, in CLI order */
} Snapshot;
void snapshot_free(Snapshot *s);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Snapshot, snapshot_free)
Snapshot *snapshot(void);
Snapshot *observed(const char *state, const char *target, const char *previous);
const char *field(const Snapshot *s, const char *key);
char *setting(const char *key);
#define expect(key, value) do { g_autofree char *v_ = setting(key); EQ(v_, (value)); } while (0)
