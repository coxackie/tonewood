#pragma once
#include "graph.h"

#define WINDOW 8192
#define TOLERANCE 2e-6
typedef struct { float l, r; } Frame;
typedef struct { int16_t l, r; } Tap;
typedef struct { double l[WINDOW], r[WINDOW]; } Impulse;
void write_wav(const char *path, int rate, const Tap *taps, int count);
void room(const char *route, const Tap *taps, int count); /* 48000, import then unlink */
void write_frames(const Frame *data, size_t count); /* in.raw */
Frame *recording(size_t *count); /* owned out.raw, checked finite and unclipped */
pid_t recorder(int rate); /* record downstream to out.raw */
pid_t player(int rate, const char *input, const char *name, const char *target); /* NULL target = default */
typedef struct { pid_t player, recorder, feeder; char *path; int rate; const char *target; } Playback;
char *live_path(const char *target, int rate); /* owned signature, NULL until running */
/* Read in.raw, or join a NULL-terminated list of tracks, preserving the live path. */
Playback playback(int rate, const char *target, bool via_default, const char *const tracks[]);
void finish_playback(Playback p);
void capture(int rate, const char *target, bool via_default);
double measure(int rate, const char *target, bool via_default, double expected); /* single gain; NAN to measure */
Impulse *impulse(int rate, const Impulse *expected); /* owned */
int latency(int rate, const double *kernel, int count);
int pulse_timing(int rate, int *reported);

/* Scheduler samples are taken without any live graph observer. */
typedef struct { int64_t ns, slices; } Schedule;
Schedule schedule(pid_t pid);
int private_kib(pid_t pid);
void cpu(const pid_t *pids, int count);
void playing_cost(pid_t host);
void idle(const pid_t *pids, int count, int seconds);
