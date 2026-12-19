#pragma once
#include "graph.h"

pid_t private_bus(void); /* before session, dbus enabled for private policy */
void mpris_player(void);
int pause_count(void); /* dispatch pending calls, cumulative */
void pair(Device *a, Device *b);
typedef struct { int64_t play, target, links[2]; } Path;
Path active_path(const char *name, bool filtered);
pid_t play_stream(const char *name, const char *target, const char *input); /* NULL input = /dev/zero */
