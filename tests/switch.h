#pragma once
#include "policy.h"
#include "audio.h"

pid_t monitor(void); /* both sinks on one clock -> capture.raw */
void detached(void);
void sample_load(const char *label, Session services, pid_t host, int seconds);
typedef struct { int private, pss, anon, shared, fds; } Footprint;
Footprint footprint(pid_t pid);
int dirty_heap(pid_t pid);
