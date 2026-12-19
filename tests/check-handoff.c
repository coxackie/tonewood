/* Deactivation must not look like output loss to the private MPRIS player. */
#include "policy.h"

static void foreground(Device sink)
{
    g_autoptr(Json) before = graph();
    g_autofree char *server = g_strdup_printf("%u", cookie(before));
    g_autofree char *target = g_strdup_printf("%" G_GINT64_FORMAT, sink.serial);
    pid_t host = START(engine, "--device", server, target);
    WAIT(3, is_routed());
    g_assert_cmpint(host_pid(), ==, host);
    g_autoptr(Json) g = graph();
    Json *capture = node(g, EFFECT), *output = node(g, OUT);
    g_assert_cmpint(number(output, "/info/props/target.object"), ==, sink.serial);
    EQ(text(capture, "/info/props/tonewood.mode"), "device");
    EQ(text(capture, "/info/props/node.description"), "Tonewood (Audio Processing)");
    EQ(text(output, "/info/props/node.description"), "Tonewood (Audio Processing)");
    EQ(default_output(g), SINK);

    /* With a bus, PipeWire also has its module-rt thread. Require a clean exit. */
    assert(!kill(host, SIGTERM));
    g_assert_cmpint(finish(host, 3), ==, 0);
    WAIT(3, !has_node(EFFECT));
    check_clean();
}

int main(int argc, char **argv)
{
    (void)argv;
    assert(argc == 1);
    test_init();
    pid_t bus = private_bus();
    mpris_player();
    pid_t server = start_server(48000), policy = start_policy();
    Device sink = add_sink(SINK, 1000, NULL);
    WAIT(3, is_default(SINK));
    foreground(sink);

    pid_t player = play_stream(PLAY, NULL, NULL);
    int64_t original = active_path(SINK, false).play;
    for (int eq = 0; eq < 2; eq++) {
        g_autofree char *route = activate();
        g_assert_cmpint(active_path(SINK, true).play, ==, original);
        if (eq) apply(route, "eq", "-6@pk:1000:3:1");
        apply(route, "deactivate");
        g_assert_cmpint(active_path(SINK, false).play, ==, original);
        g_autofree char *filters = RUN("pw-metadata", "-n", "filters");
        assert(!strstr(filters, "filter.smart.target"));
        g_assert_cmpint(pause_count(), ==, 0);
    }
    puts("Same player returned to direct playback without Pause, dry and with EQ");

    /* Positive control: the policy must actually recognise this player. */
    destroy_id(sink.id);
    WAIT(3, pause_count() > 0);
    g_assert_cmpint(pause_count(), ==, 1);
    puts("Removing the simulated speakers sent exactly one MPRIS Pause");
    stop(player);
    stop(policy);
    stop(server);
    stop(bus);
}
