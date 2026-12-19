#define _POSIX_C_SOURCE 200809L
#include "transition.h"
#include <pipewire/extensions/profiler.h>
#include <pipewire/impl.h>
#include <spa/param/profiler.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <stdio.h>

/* A remote Props change reports installation, not processed samples. Count
 * only completed quanta for our node which started after the readback. */
static void profile(void *data, const struct spa_pod *pod)
{
    struct progress *p = data;
    struct spa_pod *obj;
    SPA_POD_STRUCT_FOREACH(pod, obj) {
        if (!spa_pod_is_object_type(obj, SPA_TYPE_OBJECT_Profiler))
            continue;
        struct spa_pod_prop *prop;
        struct spa_fraction rate = {0};
        int64_t duration = 0, unused, signal, awake, finish;
        uint32_t id, flags;
        const char *name;
        SPA_POD_OBJECT_FOREACH((struct spa_pod_object *)obj, prop) {
            if (prop->key == SPA_PROFILER_clock) {
                if (spa_pod_parse_struct(&prop->value, SPA_POD_Int(&flags), SPA_POD_Int(&id),
                        SPA_POD_String(&name), SPA_POD_Long(&unused), SPA_POD_Fraction(&rate),
                        SPA_POD_Long(&unused), SPA_POD_Long(&duration)) < 0 ||
                    duration <= 0 || duration > (p->rate ? p->rate : 48000))
                    break;
            } else if (prop->key == SPA_PROFILER_followerBlock && duration &&
                       spa_pod_parse_struct(&prop->value, SPA_POD_Int(&id), SPA_POD_String(&name),
                           SPA_POD_Long(&unused), SPA_POD_Long(&signal), SPA_POD_Long(&awake),
                           SPA_POD_Long(&finish)) >= 0 && id == p->sink &&
                       signal > p->after && awake >= signal && finish >= awake) {
                /* A detached sink has no negotiated destination format yet. */
                if (!p->rate) p->rate = rate.denom;
                if (rate.num != 1 || rate.denom != p->rate)
                    p->lost = true;
                p->frames += duration;
                p->after = signal;
                break;
            }
        }
    }
}

void reset_progress(struct progress *p)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    p->after = SPA_TIMESPEC_TO_NSEC(&t);
    p->frames = 0;
}

bool watch_cycles(struct progress *p, struct pw_core *core, struct pw_registry *registry, uint32_t id)
{
    static const struct pw_profiler_events events = {
        .version = PW_VERSION_PROFILER_EVENTS, .profile = profile,
    };
    if (!id || !pw_context_load_module(pw_core_get_context(core), PW_EXTENSION_MODULE_PROFILER, NULL, NULL))
        return false;
    struct pw_proxy *proxy = pw_registry_bind(registry, id, PW_TYPE_INTERFACE_Profiler, PW_VERSION_PROFILER, 0);
    if (!proxy)
        return false;
    reset_progress(p);
    pw_proxy_add_object_listener(proxy, &p->hook, &events, p);
    return true;
}

bool make_ramp(struct graphs *g, float start, float stop)
{
    /* The 1.6.12 ramp starts at zero and clamps literal duration/stop to
     * zero. Feed those controls from Notify and scale its unit envelope. */
    strcpy(g->marker[TRIM], "fade");
    g->mult[TRIM] = stop - start;
    g->add[TRIM] = start;
    int n = snprintf(g->text[TRIM], sizeof g->text[TRIM], "{ nodes = [ "
        "{ type=builtin label=linear name=seconds control={ Add=0.02 } } "
        "{ type=builtin label=linear name=unit control={ Add=1 } } "
        "{ type=builtin label=ramp name=clock } "
        "{ type=builtin label=linear name=fade control={ Mult=%.9g Add=%.9g } } "
        "{ type=builtin label=mult name=l } { type=builtin label=mult name=r } ] "
        "links = [ { output=\"seconds:Notify\" input=\"clock:Duration (s)\" } "
        "{ output=\"unit:Notify\" input=\"clock:Stop\" } { output=\"clock:Out\" input=\"fade:In\" } "
        "{ output=\"fade:Out\" input=\"l:In 2\" } { output=\"fade:Out\" input=\"r:In 2\" } ] "
        "inputs=[ \"l:In 1\" \"r:In 1\" ] outputs=[ \"l:Out\" \"r:Out\" ] }", stop - start, start);
    return n > 0 && (size_t)n < sizeof g->text[TRIM];
}
