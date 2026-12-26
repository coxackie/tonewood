#define _GNU_SOURCE
#include "follow.h"
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct input {
    struct input *next;
    uint32_t id, node;
    int channel;
};

/* Only public session data goes on the owner's client. The key stays private.
 * A sync orders detachment and publication before the next helper connects. */
static void publish(struct follower *f, const char *state)
{
    char text[96];
    f->state = state;
    snprintf(text, sizeof text, "%" PRIu64 ":%" PRIu64 ":%s", f->generation, f->target.serial, state);
    struct spa_dict_item item = SPA_DICT_ITEM_INIT(FOLLOW_STATE, text);
    pw_core_update_properties(f->core, &SPA_DICT_INIT(&item, 1));
}

static void detach(struct follower *f)
{
    f->sync = -1;
    pw_loop_update_timer(f->loop, f->deadline, NULL, NULL, false);
    for (unsigned i = 0; i < 2; i++) {
        struct leg *l = &f->legs[i];
        if (l->link) pw_proxy_destroy((struct pw_proxy *)l->link);
        *l = (struct leg){0};
    }
}

static void failed(struct follower *f)
{
    detach(f);
    publish(f, "failed");
}

static void prepare(struct follower *f, const char *state)
{
    publish(f, state);
    if (!f->child && (f->sync = pw_core_sync(f->core, PW_ID_CORE, 0)) < 0)
        failed(f);
}

static bool running(struct follower *f)
{
    return output_state(&f->outputs, f->sink) == PW_NODE_STATE_RUNNING;
}

static bool stereo(struct follower *f, struct endpoint *e)
{
    for (struct input *p = f->ports; p; p = p->next) {
        if (p->node != e->node) continue;
        if (p->channel < 0 || e->in[p->channel]) return false;
        e->in[p->channel] = p->id;
    }
    return e->in[0] && e->in[1];
}

static bool check_pair(struct follower *f)
{
    int32_t rate = output_rate(&f->outputs, f->target.node);
    if (rate && rate != 44100 && rate != 48000) {
        failed(f);
        return false;
    }
    if (spa_streq(f->state, "linking") && rate && f->legs[0].negotiated && f->legs[1].negotiated) {
        pw_loop_update_timer(f->loop, f->deadline, NULL, NULL, false);
        publish(f, "ready");
    }
    return true;
}

static void reconsider(struct outputs *outputs)
{
    struct follower *f = SPA_CONTAINER_OF(outputs, struct follower, outputs);
    if (f->stopped || !f->sink || !f->out[0] || !f->out[1]) return;
    struct endpoint next = {0};
    next.node = effective_sink(outputs, &next.serial);
    if (!next.node) {
        next.hold = "waiting";
    } else {
        output_key(outputs, next.node, next.key);
        if (!*next.key || !stereo(f, &next) || output_state(outputs, next.node) == PW_NODE_STATE_ERROR)
            next.hold = "unsupported";
        else if (output_conflict(outputs))
            next.hold = "conflict";
    }
    struct endpoint *old = &f->target;
    if (old->serial == next.serial && old->node == next.node && spa_streq(old->key, next.key) &&
        !memcmp(old->in, next.in, sizeof next.in) && spa_streq(old->hold, next.hold)) {
        /* Even if playback restarts before SIGCHLD, a pre-pause confirmation
         * cannot authorise the newly running stream. */
        if (f->child && !running(f)) f->interrupted = true;
        if (!running(f) && (spa_streq(f->state, "ready") || spa_streq(f->state, "linking"))) {
            detach(f);
            publish(f, "pending");
        } else if (spa_streq(f->state, "pending") && running(f))
            prepare(f, "verifying");
        else if (spa_streq(f->state, "linking") || spa_streq(f->state, "ready"))
            check_pair(f);
        return;
    }
    detach(f);
    f->generation++;
    f->target = next;
    if (next.hold) {
        publish(f, next.hold);
        return;
    }
    prepare(f, "switching");
}

static void link_info(void *data, const struct pw_link_info *info)
{
    struct leg *leg = data;
    struct follower *f = leg->owner;
    unsigned i = leg == &f->legs[1];
    if (info->state < 0 || info->output_node_id != f->output || info->input_node_id != f->target.node ||
        info->output_port_id != f->out[i] || info->input_port_id != f->target.in[i]) {
        failed(f);
        return;
    }
    leg->id = info->id;
    leg->negotiated = info->state == PW_LINK_STATE_ACTIVE;
    check_pair(f);
}

static void connect_pair(struct follower *f)
{
    static const struct pw_link_events events = {.version = PW_VERSION_LINK_EVENTS, .info = link_info};
    if (!check_pair(f)) return;
    struct timespec limit = {.tv_sec = 3};
    if (pw_loop_update_timer(f->loop, f->deadline, &limit, NULL, false) < 0)
        return failed(f);
    for (unsigned i = 0; i < 2; i++) {
        struct pw_properties *props = pw_properties_new(PW_KEY_LINK_PASSIVE, "true", NULL);
        if (!props) return failed(f);
        pw_properties_setf(props, PW_KEY_LINK_OUTPUT_NODE, "%u", f->output);
        pw_properties_setf(props, PW_KEY_LINK_INPUT_NODE, "%u", f->target.node);
        pw_properties_setf(props, PW_KEY_LINK_OUTPUT_PORT, "%u", f->out[i]);
        pw_properties_setf(props, PW_KEY_LINK_INPUT_PORT, "%u", f->target.in[i]);
        struct leg *l = &f->legs[i];
        l->owner = f;
        l->link = pw_core_create_object(f->core, "link-factory", PW_TYPE_INTERFACE_Link,
                                        PW_VERSION_LINK, &props->dict, 0);
        pw_properties_free(props);
        if (!l->link || pw_link_add_listener(l->link, &l->hook, &events, l) < 0)
            return failed(f);
    }
}

/* At most one helper. Superseded work must finish before another writer can
 * touch the slots; only the latest successful generation may create links. */
static void finished(void *data, int signo)
{
    struct follower *f = data;
    int status;
    (void)signo;
    if (!f->child || waitpid(f->child, &status, WNOHANG) != f->child) return;
    f->child = 0;
    if (f->stopped) return;
    if (!f->out[0] || !f->out[1] ||
        !(spa_streq(f->state, "switching") || spa_streq(f->state, "verifying"))) return;
    if (f->job != f->generation) {
        prepare(f, f->state);
    } else if ((status == 0 && f->interrupted) || (WIFEXITED(status) && WEXITSTATUS(status) == 2)) {
        publish(f, "pending");
        reconsider(&f->outputs);
    } else if (status == 0) {
        prepare(f, "linking");
    } else {
        failed(f);
    }
}

void follow_done(struct follower *f, int seq)
{
    if (f->stopped || f->sync != seq) return;
    f->sync = -1;
    if (spa_streq(f->state, "linking")) {
        if (running(f)) connect_pair(f);
        else publish(f, "pending");
        return;
    }
    char binding[80];
    snprintf(binding, sizeof binding, "%u:%" PRIu64 ":%" PRIu64, f->cookie, f->serial, f->generation);
    f->job = f->generation;
    f->interrupted = false;
    pid_t child = fork();
    if (!child) {
        char *args[] = { "tonewoodctl", "--switch", binding, NULL };
        if (close_range(3, ~0u, CLOSE_RANGE_CLOEXEC) == 0)
            fexecve(f->helper_fd, args, environ);
        _exit(127);
    }
    if (child < 0) return failed(f);
    f->child = child;
}

/* A concurrent metadata bind can hide the effective change. Allow one
 * fresh read without disturbing an independent link negotiation deadline. */
static void recheck(struct outputs *outputs, bool schedule)
{
    struct follower *f = SPA_CONTAINER_OF(outputs, struct follower, outputs);
    struct timespec delay = {.tv_nsec = 100 * SPA_NSEC_PER_MSEC};
    pw_loop_update_timer(f->loop, f->recheck, schedule ? &delay : NULL, NULL, false);
}

static void refresh(void *data, uint64_t count)
{
    struct follower *f = data;
    (void)count;
    if (!f->stopped) refresh_default(&f->outputs);
}

static void timeout(void *data, uint64_t count)
{
    struct follower *f = data;
    (void)count;
    if (!f->stopped && spa_streq(f->state, "linking")) failed(f);
}

bool follow_init(struct follower *f, struct pw_loop *loop)
{
    /* Keep the matching executable, not a running controller. Even a resume
     * in the middle of package replacement must use this generation. */
    char path[PATH_MAX];
    struct stat st;
    if (!sibling_path(path, sizeof path, "tonewoodctl")) return false;
    f->helper_fd = open(path, O_PATH | O_CLOEXEC | O_NOFOLLOW);
    if (f->helper_fd < 0 || fstat(f->helper_fd, &st) || !S_ISREG(st.st_mode) || !(st.st_mode & 0111))
        return false;
    f->loop = loop;
    f->deadline = pw_loop_add_timer(loop, timeout, f);
    f->recheck = pw_loop_add_timer(loop, refresh, f);
    return f->deadline && f->recheck && pw_loop_add_signal(loop, SIGCHLD, finished, f);
}

void follow_start(struct follower *f, struct pw_core *core, uint32_t cookie)
{
    f->core = core;
    f->cookie = cookie;
    f->outputs.resident = true;
    f->outputs.notify = reconsider;
    f->outputs.recheck = recheck;
    f->sync = -1;
    publish(f, "waiting");
}

bool follow_added(struct follower *f, uint32_t id, const char *type, const struct spa_dict *props)
{
    if (spa_streq(type, PW_TYPE_INTERFACE_Node)) {
        if (id == f->sink)
            return spa_atou64(spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL), &f->serial, 10);
        if (spa_streq(f->state, "waiting") && spa_streq(spa_dict_lookup(props, PW_KEY_MEDIA_CLASS), "Audio/Sink"))
            recheck(&f->outputs, true);
    }
    if (spa_streq(type, PW_TYPE_INTERFACE_Link) && f->output) {
        uint32_t src;
        if (spa_atou32(spa_dict_lookup(props, PW_KEY_LINK_OUTPUT_NODE), &src, 10) && src == f->output) {
            /* Our retired links may still be announced. A foreign edge cannot
             * be gated by detaching our pair: withdraw our own loopback. */
            uint32_t owner;
            return spa_atou32(spa_dict_lookup(props, PW_KEY_CLIENT_ID), &owner, 10) &&
                   owner == pw_proxy_get_bound_id((struct pw_proxy *)pw_core_get_client(f->core));
        }
    }
    if (!spa_streq(type, PW_TYPE_INTERFACE_Port)) return true;
    uint32_t node;
    if (!spa_atou32(spa_dict_lookup(props, PW_KEY_NODE_ID), &node, 10)) return false;
    const char *dir = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
    const char *ch = spa_dict_lookup(props, PW_KEY_AUDIO_CHANNEL);
    int index = spa_streq(ch, "FL") ? 0 : spa_streq(ch, "FR") ? 1 : -1;
    if (node == f->output && spa_streq(dir, "out")) {
        if (index < 0 || f->out[index]) return false;
        f->out[index] = id;
    } else if (spa_streq(dir, "in")) {
        struct input *p = malloc(sizeof *p);
        if (!p) return false;
        *p = (struct input){f->ports, id, node, index};
        f->ports = p;
    } else return true;
    reconsider(&f->outputs);
    return true;
}

void follow_removed(struct follower *f, uint32_t id)
{
    for (struct input **p = &f->ports; *p; p = &(*p)->next) {
        if ((*p)->id != id) continue;
        struct input *old = *p;
        *p = old->next;
        free(old);
        reconsider(&f->outputs);
        break;
    }
    bool lost = id == f->target.node;
    forget_output(&f->outputs, id);
    if (lost && spa_streq(f->state, "waiting")) recheck(&f->outputs, true);
    for (unsigned i = 0; i < 2; i++) {
        if (id == f->out[i]) {
            f->out[i] = 0;
            f->generation++;
            f->target.node = PW_ID_ANY;
            failed(f);
        }
        if (id == f->legs[i].id) failed(f);
    }
}

void follow_clear(struct follower *f)
{
    f->stopped = true;
    if (f->child) kill(f->child, SIGKILL);
    close(f->helper_fd);
    detach(f);
    forget_output(&f->outputs, PW_ID_ANY);
    while (f->ports) follow_removed(f, f->ports->id);
}
