#define _GNU_SOURCE
#include "effects.h"
#include "bands.h"
#include <errno.h>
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

static bool invalid(unsigned line, const char *reason)
{
    if (line) fprintf(stderr, "tonewoodctl: AutoEQ line %u: %s\n", line, reason);
    else fprintf(stderr, "tonewoodctl: AutoEQ: %s\n", reason);
    return false;
}

bool import_autoeq(const char *path, struct chain *c)
{
    if (*path != '/')
        return invalid(0, "use an absolute file path");
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0)
        return invalid(0, errno == ELOOP ? "choose a regular file, not a symbolic link" : strerror(errno));
    char buf[16384];
    struct stat st;
    const char *error = NULL;
    if (fstat(fd, &st) < 0) error = "cannot inspect the file";
    else if (!S_ISREG(st.st_mode)) error = "choose a regular file";
    else if (st.st_size <= 0 || st.st_size >= (off_t)sizeof buf) error = "file must be nonempty and under 16 KiB";
    else if (read(fd, buf, sizeof buf) != st.st_size) error = "cannot read the complete file";
    close(fd);
    if (error) return invalid(0, error);
    char *end = buf + st.st_size;
    *end = 0;
    static const char bom[] = "\xef\xbb\xbf";
    char *rest = buf;
    if (spa_strstartswith(rest, bom))
        rest += sizeof bom - 1;
    char bands[BAND_BYTES];
    float preamp = 0;
    unsigned index = 0, row = 0;
    size_t used = 0;
    while (rest && rest < end) {
        row++;
        char *line = strsep(&rest, "\n");
        size_t len = strlen(line);
        /* An embedded NUL makes strsep report EOF before the actual end. */
        if (!rest && line + len != end) return invalid(row, "unexpected NUL byte; use a text file");
        if (strstr(line, bom)) return invalid(row, "only one UTF-8 BOM is allowed, at the start of the file");
        if (len && line[len - 1] == '\r')
            line[--len] = 0;
        /* Inspect indentation without trimming active directives. */
        char first = line[strspn(line, " \t")];
        if (!first || first == '#')
            continue;
        if (strchr(line, '#')) return invalid(row, "put comments on separate lines");
        if (*line == ' ' || line[len - 1] == ' ' || strchr(line, '\t') || strstr(line, "  "))
            return invalid(row, "use single spaces between fields, with no indentation or trailing spaces");
        if (spa_strstartswith(line, "GraphicEQ:"))
            return invalid(row, "GraphicEQ: points are unsupported; use a parametric or fixed-band export");
        if (!index) {
            if (!take(&line, "Preamp:") || !spa_atof(decimal(&line), &preamp) ||
                !spa_streq(line, "dB") || !(preamp >= -24 && preamp <= 0))
                return invalid(row, "expected Preamp: VALUE dB with a decimal from -24 to 0");
        } else {
            if (index > MAX_BANDS) return invalid(row, "at most 32 filters are supported");
            char number[16];
            snprintf(number, sizeof number, "%u:", index);
            if (!take(&line, "Filter") || !take(&line, number) || !take(&line, "ON")) {
                char expected[48];
                snprintf(expected, sizeof expected, "expected Filter %u: ON", index);
                return invalid(row, expected);
            }
            const char *kind = strsep(&line, " ");
            enum shape type = filter_type(kind);
            const char *hz, *gain = "0", *q;
            double frequency, db = 0, quality;
            if (type == SHAPES) return invalid(row, "expected PK, LSC, HSC, HP, LP, HPQ, LPQ or NO");
            if (!take(&line, "Fc") || !(hz = decimal(&line)) || !spa_atod(hz, &frequency) || !take(&line, "Hz"))
                return invalid(row, "expected Fc VALUE Hz with a decimal frequency");
            if (has_gain(type) && (!take(&line, "Gain") || !(gain = decimal(&line)) ||
                                   !spa_atod(gain, &db) || !take(&line, "dB")))
                return invalid(row, "expected Gain VALUE dB with a decimal gain");
            if (!has_gain(type) && line && spa_strstartswith(line, "Gain"))
                return invalid(row, "omit Gain for pass and notch filters");
            if (!line && type == NOTCH)
                return invalid(row, "notch needs an explicit Q (0.1 to 20); Equalizer APO defaults to 30");
            if (!line && (spa_streq(kind, "HP") || spa_streq(kind, "LP"))) q = PASS_Q;
            else if (!take(&line, "Q") || !(q = decimal(&line)) || line)
                return invalid(row, "expected Q VALUE at the end of the line");
            if (!spa_atod(q, &quality)) return invalid(row, "invalid Q value");
            if (!valid_band(type, frequency, db, quality)) {
                if (fabs(db) > BAND_MAX_DB) return invalid(row, "Gain must be -24 to 24 dB");
                if (quality < BAND_MIN_Q || quality > max_q(type))
                    return invalid(row, max_q(type) == PASS_MAX_Q ? "Q must be 0.1 to 2" : "Q must be 0.1 to 20");
                return invalid(row, has_gain(type) ? "Fc must be above 0 and below 22050 Hz at float precision" :
                                                      "Fc must be 20 to 20000 Hz");
            }
            int n = snprintf(bands + used, sizeof bands - used, "%s%s:%s:%s:%s",
                             used ? "," : "", band_kinds[type], hz, gain, q);
            if (n < 0 || (size_t)n >= sizeof bands - used)
                return invalid(row, "filter list exceeds 2047 bytes; shorten the decimal values");
            used += n;
        }
        index++;
    }
    if (!used) return invalid(0, index ? "expected at least one filter after Preamp:" : "missing Preamp: and filters");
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
