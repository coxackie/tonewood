#pragma once

#include <stdbool.h>

/* Controller exit status. Does not initialise PipeWire or touch a route. */
int autostart(const char *action);

/* Only public Follow selects supervision. Never wait for a start under the route lock. */
bool supervision(bool *enabled);
int start_service(void);

/* Only the private service launcher returns, with a pipe for the verified engine PID. */
int service_launcher(void);
