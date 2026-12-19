/* Private loopback fixture, independent of the engine and its ownership markers. */
#define _POSIX_C_SOURCE 200809L
#include <pipewire/impl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

static void stop(void *data, int signo)
{
    (void)signo;
    pw_main_loop_quit(data);
}

static void disconnected(void *data)
{
    pw_main_loop_quit(data);
}

int main(int argc, char **argv)
{
    static const struct pw_impl_module_events events = {
        .version = PW_VERSION_IMPL_MODULE_EVENTS,
        .destroy = disconnected,
    };
    struct spa_hook listener = {0};
    int status = EXIT_FAILURE;

    if (argc != 2 ||
        !spa_streq(getenv("PIPEWIRE_RUNTIME_DIR"), "/run/phase1") ||
        !spa_streq(getenv("PIPEWIRE_REMOTE"), "phase1"))
        return EXIT_FAILURE;

    pw_init(NULL, NULL);
    struct pw_main_loop *loop = pw_main_loop_new(NULL);
    if (!loop)
        goto done;
    struct pw_loop *main_loop = pw_main_loop_get_loop(loop);
    if (!pw_loop_add_signal(main_loop, SIGTERM, stop, loop) ||
        !pw_loop_add_signal(main_loop, SIGINT, stop, loop))
        goto free_loop;
    struct pw_context *context = pw_context_new(main_loop, NULL, 0);
    if (!context)
        goto free_loop;
    struct pw_impl_module *module = pw_context_load_module(
        context, "libpipewire-module-loopback", argv[1], NULL);
    if (module) {
        pw_impl_module_add_listener(module, &listener, &events, loop);
        if (pw_main_loop_run(loop) >= 0)
            status = EXIT_SUCCESS;
    } else {
        perror("load module");
    }
    /* The context owns the module, which may already have self-destructed. */
    pw_context_destroy(context);
free_loop:
    pw_main_loop_destroy(loop);
done:
    pw_deinit();
    return status;
}
