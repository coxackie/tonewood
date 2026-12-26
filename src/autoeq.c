#define _GNU_SOURCE
#include "effects.h"
#include "bands.h"
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

/* Accept the parametric text format only. Never give the native loader a
 * partially understood file: it can silently skip bands or the preamp. */
static bool take(char **line, const char *word)
{
    return spa_streq(strsep(line, " "), word);
}

static const char *decimal(char **line)
{
    const char *s = strsep(line, " ");
    if (!s)
        return NULL;
    const char *p = *s == '-' ? s + 1 : s;
    size_t n = strspn(p, "0123456789");
    if (!n)
        return NULL;
    p += n;
    if (*p == '.') {
        p++;
        p += strspn(p, "0123456789");
    }
    return !*p && p[-1] != '.' ? s : NULL;
}

static enum shape filter_type(const char *kind)
{
    static const char *const names[] = { "PK", "LSC", "HSC", "HPQ", "LPQ", "NO" };
    static_assert(SPA_N_ELEMENTS(names) == SHAPES);
    if (spa_streq(kind, "HP")) return HIGH_PASS;
    if (spa_streq(kind, "LP")) return LOW_PASS;
    for (int i = 0; i < SHAPES; i++)
        if (spa_streq(kind, names[i])) return i;
    return SHAPES;
}

bool import_autoeq(const char *path, struct chain *c)
{
    if (*path != '/')
        return false;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0)
        return false;
    char buf[16384];
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
              st.st_size < (off_t)sizeof buf && read(fd, buf, sizeof buf) == st.st_size;
    close(fd);
    if (!ok || memchr(buf, 0, st.st_size))
        return false;
    buf[st.st_size] = 0;
    static const char bom[] = "\xef\xbb\xbf";
    char *rest = buf;
    if (spa_strstartswith(rest, bom))
        rest += sizeof bom - 1;
    if (strstr(rest, bom))
        return false;
    char bands[BAND_BYTES];
    float preamp = 0;
    unsigned index = 0;
    size_t used = 0;
    while (rest && *rest) {
        char *line = strsep(&rest, "\n");
        size_t len = strlen(line);
        if (len && line[len - 1] == '\r')
            line[len - 1] = 0;
        /* Inspect indentation without trimming active directives. */
        char first = line[strspn(line, " \t")];
        if (!first || first == '#')
            continue;
        if (!index) {
            if (!take(&line, "Preamp:") || !spa_atof(decimal(&line), &preamp) ||
                !spa_streq(line, "dB"))
                return false;
        } else {
            char number[16];
            snprintf(number, sizeof number, "%u:", index);
            if (!take(&line, "Filter") || !take(&line, number) || !take(&line, "ON"))
                return false;
            const char *kind = strsep(&line, " ");
            enum shape type = filter_type(kind);
            const char *hz, *gain = "0", *q;
            if (type == SHAPES || !take(&line, "Fc") || !(hz = decimal(&line)) || !take(&line, "Hz"))
                return false;
            if (has_gain(type) && (!take(&line, "Gain") || !(gain = decimal(&line)) || !take(&line, "dB")))
                return false;
            if (!line && type == NOTCH) {
                fputs("tonewoodctl: notch needs an explicit Q (0.1 to 20); Equalizer APO defaults to 30\n", stderr);
                return false;
            }
            if (!line && (spa_streq(kind, "HP") || spa_streq(kind, "LP"))) q = PASS_Q;
            else if (!take(&line, "Q") || !(q = decimal(&line)) || line) return false;
            int n = snprintf(bands + used, sizeof bands - used, "%s%s:%s:%s:%s",
                             used ? "," : "", band_kinds[type], hz, gain, q);
            if (n < 0 || (size_t)n >= sizeof bands - used)
                return false;
            used += n;
        }
        index++;
    }
    if (!used) return false;
    if (graphic_layout(bands)) {
        c->curve = NULL;
        strcpy(c->graphic_bands, bands);
        c->graphic_preamp_db = preamp;
        c->graphic_enabled = true;
    } else {
        strcpy(c->bands, bands);
        c->preamp_db = preamp;
        c->enabled |= 1u << EQ;
    }
    return true;
}
