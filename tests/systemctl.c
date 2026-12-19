/* Stand-in for the user manager. Never invoke systemctl or start a service. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    assert(!strcmp(getenv("PIPEWIRE_RUNTIME_DIR"), "/run/phase1"));
    assert(argc == 7);
    assert(!strcmp(argv[1], "--user") && !strcmp(argv[2], "--no-pager") && !strcmp(argv[3], "--no-ask-password"));
    assert(!strcmp(argv[argc - 1], "tonewood.service"));
    const char *action = argv[4];
    FILE *log = fopen("/tmp/login-calls", "a");
    assert(log && fprintf(log, "%s\n", action) > 0 && !fclose(log));
    if (!strcmp(action, "show")) {
        assert(!strcmp(argv[5], "--property=UnitFileState"));
        fputs("UnitFileState=", stdout);
        FILE *state = fopen("/tmp/login-state", "r");
        assert(state);
        int c;
        while ((c = fgetc(state)) != EOF) putchar(c);
        fclose(state);
        return access("/tmp/login-unavailable", F_OK) == 0;
    }
    assert(!strcmp(argv[5], "--quiet"));
    assert(!strcmp(action, "enable") || !strcmp(action, "disable"));
    if (!access("/tmp/login-refused", F_OK)) return 1;
    if (!access("/tmp/login-ignored", F_OK)) return 0;
    FILE *state = fopen("/tmp/login-state", "w");
    assert(state && fprintf(state, "%sd\n", action) > 0 && !fclose(state));
    return 0;
}
