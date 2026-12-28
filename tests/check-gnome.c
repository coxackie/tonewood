/* The panel and its in-Shell assertions remain JS. Only this driver runs outside Shell. */
#include "policy.h"
#include <sys/wait.h>

#define EXT "share/gnome-shell/extensions/tonewood@local/"
#define DESKTOP "io.github.coxackie.Tonewood.desktop"

int main(int argc, char **argv)
{
    (void)argv;
    assert(argc == 1);
    test_init();
    pid_t bus = private_bus();
    assert(!symlink("/fonts", "/etc/fonts"));
    assert(!g_mkdir_with_parents("lib/tonewood", 0700));
    DO("cp", BIN "tonewood", BIN "tonewoodctl", BIN "dynamic-bass.so", BIN "sample-limiter.so", "lib/tonewood/");
    controller = "./lib/tonewood/tonewoodctl"; /* Verify against the same engine inode as Shell. */
    DO("make", "-s", "PREFIX=/tmp", "install-gnome", "build/" DESKTOP);
    assert(file_contains(EXT "LICENSE", "Version 3, 29 June 2007"));
    assert(!access(EXT "wave-symbolic.svg", R_OK));
    assert(!rename(EXT "extension.js", EXT "panel.js"));
    assert(!rename(EXT "controller.js", EXT "native.js"));
    DO("cp", "/tests/gnome-controller.js", EXT "controller.js");
    DO("cp", "/tests/gnome.js", EXT "extension.js");
    assert(!g_mkdir_with_parents("share/applications", 0700));
    g_autofree char *entry = read_text(BIN DESKTOP);
    g_autoptr(GString) desktop = g_string_new(entry);
    /* Unlike GTK, touch never completes a startup notification. */
    assert(g_string_replace(desktop, "StartupNotify=true", "StartupNotify=false", 0) == 1);
    assert(g_string_replace(desktop, "Exec=tonewood-gtk\n", "Exec=/usr/bin/touch /tmp/launched\n", 0) == 1);
    assert(g_string_replace(desktop, "Exec=tonewood-gtk --preferences\n",
                            "Exec=/usr/bin/touch /tmp/preferences\n", 0) == 1);
    write_text("share/applications/" DESKTOP, desktop->str);
    DO("gsettings", "set", "org.gnome.shell", "enabled-extensions", "['tonewood@local']");
    Session s = session(48000);
    pid_t shell = START("gnome-shell", "--headless", "--no-x11", "--virtual-monitor", "800x600");
    WAIT(18, !access("guard", F_OK) || !access("result", F_OK) || waitpid(shell, NULL, WNOHANG) == shell);
    if (!access("guard", F_OK)) {
        g_autofree char *binding = setting("binding");
        apply(binding, "crossfeed", "on");
        apply(binding, "compression", "on");
        apply("bypass-guard", "enable");
        pid_t stream = play_stream(PLAY, EFFECT, NULL);
        WAIT(10, !access("result", F_OK) || waitpid(shell, NULL, WNOHANG) == shell);
        stop(stream);
    }
    g_autofree char *result = read_text("result");
    EQ(result, "pass");
    g_autofree char *status = ctl("status");
    EQ(status, "inactive");
    assert(!kill(shell, SIGTERM));
    int status_code = finish(shell, 3);
    g_autofree char *log = read_text("session.log");
    if (status_code < 0 && status_code != -SIGTERM)
        g_error("Shell died on signal %d:\n%s", -status_code, log);
    char *rest = log, *line;
    while ((line = strsep(&rest, "\n")))
        if (strstr(line, "tonewood@local") && (strstr(line, "ERROR") || strstr(line, "WARNING")))
            g_error("%s", line);
    end_session(s);
    stop(bus);
    puts("GNOME Shell: installation guards, menu, failed read, guarded bypass, Preferences launch and teardown passed");
}
