#pragma once
#include "audio.h"
#include <sys/wait.h>

static void plugin_cost(const char *stage, int mask)
{
    for (int enabled = 0; enabled <= 1; ++enabled) {
        Session s = session(48000);
        g_autofree char *route = activate();
        force_clock("quantum", 512);
        if (enabled) apply(route, stage, "on");
        pid_t pids[] = { host_pid(), s.server, s.policy };
        pid_t play = busy_player();
        matched(route, enabled ? mask : 0, "verify");
        printf("%s 48 kHz / 512 frames\n", enabled ? stage : "Dry");
        cpu(pids, G_N_ELEMENTS(pids));
        assert(waitpid(play, NULL, WNOHANG) == 0);
        stop(play);
        WAIT(3, is_routed());
        idle(pids, 1, 3);
        deactivate(route);
        end_session(s);
    }
}
