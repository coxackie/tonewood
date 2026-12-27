#define _GNU_SOURCE
#include "effects.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ALNUM "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
enum { FILE_BYTES = PRESET_NAME_BYTES + sizeof ".conf" };
enum store { CONFIG, PRESETS, IMPULSES };
#define PREFERENCES "settings.conf"
#define BYPASS_GUARD "bypass-guard"
#define CHECKPOINT "last.conf"

static bool valid_name(const char *name, const char *suffix)
{
    size_t n = name ? strspn(name, ALNUM " -_") : 0;
    return n && n <= PRESET_NAME_BYTES && name[0] != ' ' && name[n - 1] != ' ' &&
           spa_streq(name + n, suffix);
}

/* Consume parent. XDG ancestors need not be private, but never follow a
 * symlink, including while creating missing components on first save. */
static int descend(int parent, const char *name, bool create, bool private)
{
    int flags = O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | (private ? O_RDONLY : O_PATH);
    int fd = openat(parent, name, flags);
    if (fd < 0 && errno == ENOENT && create &&
        (mkdirat(parent, name, 0700) == 0 || errno == EEXIST))
        fd = openat(parent, name, flags);
    close(parent);
    struct stat st;
    if (fd >= 0 && private &&
        (fstat(fd, &st) < 0 || st.st_uid != getuid() || (st.st_mode & 077))) {
        close(fd);
        errno = EACCES;
        return -1;
    }
    return fd;
}

static int store_dir(enum store store, bool create)
{
    bool config = store == CONFIG || store == PRESETS;
    const char *base = getenv(config ? "XDG_CONFIG_HOME" : "XDG_DATA_HOME");
    const char *fallback = "";
    if (!base || *base != '/') {
        base = getenv("HOME");
        if (!base || *base != '/') {
            errno = EINVAL;
            return -1;
        }
        fallback = config ? "/.config" : "/.local/share";
    }
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s%s", base, fallback);
    if (n < 0 || (size_t)n >= sizeof path) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int dir = open("/", O_DIRECTORY | O_CLOEXEC);
    char *rest = path, *part;
    while (dir >= 0 && (part = strsep(&rest, "/")))
        if (*part)
            dir = descend(dir, part, create, false);
    if (dir >= 0)
        dir = descend(dir, "tonewood", create, true);
    if (dir >= 0 && store == PRESETS)
        dir = descend(dir, "presets", create, true);
    return dir;
}

static bool valid_output(const char *key)
{
    return *key && *key != '.' && !key[strspn(key, OUTPUT_CHARS "~")];
}

/* NULL is global named-preset storage. An empty binding is never global. */
static int output_dir(enum store store, const char *output, bool create)
{
    if (output && !valid_output(output)) {
        errno = EINVAL;
        return -1;
    }
    int dir = store_dir(store, create);
    if (dir >= 0 && output)
        dir = descend(dir, "outputs", create, true);
    if (dir >= 0 && output)
        dir = descend(dir, output, create, true);
    return dir;
}

static bool private_file(const struct stat *st)
{
    return S_ISREG(st->st_mode) && st->st_uid == getuid() && st->st_nlink == 1 &&
           !(st->st_mode & 077);
}

bool valid_metadata(const struct chain *c)
{
    if ((*c->output && !valid_output(c->output)) || (*c->impulse && !valid_impulse(c->impulse)) ||
        c->ir_mix > 100 || (c->ir_mix && !*c->impulse))
        return false;
    if (*c->impulse_name) {
        char label[sizeof c->impulse_name];
        impulse_label(label, sizeof label, c->impulse_name);
        if (!*c->impulse || !spa_streq(label, c->impulse_name) || strchr(label, '/'))
            return false;
    }
    return !*c->preset || (memchr(c->preset, 0, sizeof c->preset) && valid_name(c->preset, ""));
}

bool valid_chain(const struct chain *c)
{
    return valid_metadata(c) && graph_text(c, NULL, 0);
}

static bool configured(const struct chain *c)
{
    return c->trim || *c->bands || *selected_graphic(c) || *c->impulse || *c->stereo || c->crossfeed || c->limiter_set ||
           c->bass_db || c->compression_db || c->warmth_set;
}

/* Only the final rename publishes a config and its optional private IR. */
bool publish_private(int dir, const char *file, const char *text, unsigned flags)
{
    struct stat st;
    if (fstatat(dir, file, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (flags == RENAME_NOREPLACE || !private_file(&st))
            return false;
    } else if (errno != ENOENT || flags == RENAME_EXCHANGE)
        return false;
    else
        flags = RENAME_NOREPLACE;
    char tmp[64];
    snprintf(tmp, sizeof tmp, "/proc/self/fd/%d/.config-XXXXXX", dir);
    int fd = mkstemp(tmp);
    if (fd < 0)
        return false;
    size_t n = strlen(text);
    bool ok = write(fd, text, n) == (ssize_t)n;
    if (close(fd) == 0 && ok && renameat2(AT_FDCWD, tmp, dir, file, flags) == 0) {
        if (flags == RENAME_EXCHANGE)
            unlink(tmp);
        return true;
    }
    unlink(tmp);
    return false;
}

/* Fixed keys and order reject duplicates, extensions and trailing input. */
static const char *field(char **text, const char *key)
{
    char *line = strsep(text, "\n");
    return spa_strstartswith(line, key) ? line + strlen(key) : NULL;
}

static bool flag(char **text, const char *key, unsigned stage, struct chain *c)
{
    const char *value = field(text, key);
    if (spa_streq(value, "1"))
        c->enabled |= 1u << stage;
    else if (!spa_streq(value, "0"))
        return false;
    return true;
}

static int open_private(int dir, const char *file, off_t *size)
{
    int fd = openat(dir, file, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || !private_file(&st)) {
        close(fd);
        errno = EACCES;
        return -1;
    }
    if (size) *size = st.st_size;
    return fd;
}

int checkpoint_status(const char *output)
{
    int dir = output_dir(CONFIG, output, false);
    int fd = dir < 0 ? -1 : open_private(dir, CHECKPOINT, NULL);
    int status = fd >= 0 ? 1 : errno == ENOENT ? 0 : -1;
    if (fd >= 0) close(fd);
    if (dir >= 0) close(dir);
    return status;
}

/* 1 valid text, 0 absent or malformed, -1 unreadable: do not overwrite from defaults. */
static int read_text(int dir, const char *file, char buf[CONFIG_BYTES])
{
    off_t size;
    int fd = open_private(dir, file, &size);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    bool bounded = size > 0 && size < CONFIG_BYTES;
    ssize_t n = bounded ? read(fd, buf, CONFIG_BYTES) : 0;
    close(fd);
    if (!bounded) return 0;
    if (n != size) return -1;
    if (memchr(buf, 0, size)) return 0;
    buf[size] = 0;
    return 1;
}

bool read_private_text(int dir, const char *file, char buf[CONFIG_BYTES])
{
    return read_text(dir, file, buf) == 1;
}

/* Parse into a fresh chain. Only the output binding and bypass may be inherited. */
static bool read_config(int dir, const char *file, struct chain *c, bool checkpoint)
{
    char buf[CONFIG_BYTES], *text = buf;
    if (!read_private_text(dir, file, buf) || !spa_streq(strsep(&text, "\n"), "version=1") ||
        !flag(&text, "trim_enabled=", TRIM, c) || !flag(&text, "eq_enabled=", EQ, c) ||
        !flag(&text, "ir_enabled=", IR, c) || !spa_atof(field(&text, "trim="), &c->trim) ||
        !spa_atof(field(&text, "preamp_db="), &c->preamp_db))
        return false;
    const char *bands = field(&text, "bands="), *graphic = "";
    if (!bands || strlen(bands) >= sizeof c->bands) return false;
    if (spa_strstartswith(text, "graphic_enabled=")) {
        const char *enabled = field(&text, "graphic_enabled=");
        if ((!spa_streq(enabled, "0") && !spa_streq(enabled, "1")) ||
            !spa_atof(field(&text, "graphic_preamp_db="), &c->graphic_preamp_db) ||
            !(graphic = field(&text, "graphic_bands=")) || strlen(graphic) >= sizeof c->graphic_bands)
            return false;
        c->graphic_enabled = spa_streq(enabled, "1");
        if (spa_strstartswith(text, "graphic_preset=")) {
            c->curve = graphic_curve(field(&text, "graphic_preset="));
            if (!c->curve || (!checkpoint && (*graphic || c->graphic_preamp_db))) return false;
        }
    } else if (*bands && graphic_layout(bands)) {
        /* Single-EQ saves had no layer choice. Restore the original editor
         * and preamp once, never a second copy of the same correction. */
        graphic = bands;
        bands = "";
        c->graphic_enabled = c->enabled & (1u << EQ);
        c->enabled &= ~(1u << EQ);
        c->graphic_preamp_db = c->preamp_db;
        c->preamp_db = 0;
    }
    strcpy(c->bands, bands);
    strcpy(c->graphic_bands, graphic);
    const char *ir = field(&text, "impulse=");
    const char *label = spa_strstartswith(text, "impulse_name=") ? field(&text, "impulse_name=") : "";
    const char *mix = spa_strstartswith(text, "ir_mix=") ? field(&text, "ir_mix=") : NULL;
    if (spa_strstartswith(text, "crossfeed_enabled=")) {
        if (!flag(&text, "crossfeed_enabled=", CROSSFEED, c)) return false;
        c->crossfeed = crossfeed_profile(field(&text, "crossfeed_profile="));
        if (!c->crossfeed) return false;
    }
    if (spa_strstartswith(text, "stereo_enabled=")) {
        if (!flag(&text, "stereo_enabled=", STEREO, c)) return false;
        const char *spec = field(&text, "stereo_settings=");
        if (!spec || !*spec || strlen(spec) >= sizeof c->stereo) return false;
        strcpy(c->stereo, spec);
    }
    if (spa_strstartswith(text, "limiter_enabled=") &&
        (!flag(&text, "limiter_enabled=", LIMITER, c) || !set_ceiling(c, field(&text, "limiter_db="))))
        return false;
    if (spa_strstartswith(text, "bass_enabled=") &&
        (!flag(&text, "bass_enabled=", BASS, c) || !set_bass(c, field(&text, "bass_db="))))
        return false;
    if (spa_strstartswith(text, "compression_enabled=") &&
        (!flag(&text, "compression_enabled=", COMPRESSION, c) || !set_compression(c, field(&text, "compression_db="))))
        return false;
    if (spa_strstartswith(text, "warmth_enabled=")) {
        const char *enabled = field(&text, "warmth_enabled=");
        if ((!spa_streq(enabled, "0") && !spa_streq(enabled, "1")) || !set_warmth(c, field(&text, "warmth_db=")))
            return false;
        c->warmth_enabled = spa_streq(enabled, "1");
    }
    const char *preset = checkpoint && spa_strstartswith(text, "preset=") ? field(&text, "preset=") : "";
    if (checkpoint) {
        const char *bypass = field(&text, "bypass=");
        if (!spa_streq(bypass, "0") && !spa_streq(bypass, "1"))
            return false;
        c->bypass = c->bypass || spa_streq(bypass, "1");
    }
    if (!ir || strlen(ir) >= sizeof c->impulse ||
        strlen(label) >= sizeof c->impulse_name || strlen(preset) >= sizeof c->preset || (text && *text))
        return false;
    strcpy(c->impulse, ir);
    strcpy(c->impulse_name, label);
    strcpy(c->preset, preset);
    return set_ir_mix(c, mix) && (!checkpoint || configured(c)) && valid_chain(c);
}

static int stored_ir(const char *output, const char *ir, off_t *size)
{
    int dir = output_dir(IMPULSES, output, false);
    if (dir < 0)
        return -1;
    int fd = open_private(dir, ir, size);
    close(dir);
    return fd;
}

static bool editable(int dir, const char *file, struct chain *old)
{
    if (!read_config(dir, file, old, false))
        return false;
    if (!*old->impulse)
        return true;
    int fd = stored_ir(NULL, old->impulse, NULL);
    if (fd < 0)
        return false;
    bool ok = inspect_ir(fd, false);
    close(fd);
    return ok;
}

static bool scan_presets(int dir, const char *prefix, const char *unused);

static void retire_ir(int dir, const char *ir, const char *output)
{
    /* Copied configs can share an IR. If the scan is inconclusive, keep it. */
    if (!*ir || (!output && !scan_presets(dup(dir), NULL, ir)))
        return;
    int data = output_dir(IMPULSES, output, false);
    if (data >= 0) {
        struct stat st;
        if (fstatat(data, ir, &st, AT_SYMLINK_NOFOLLOW) == 0 && private_file(&st))
            unlinkat(data, ir, 0);
        close(data);
    }
}

static bool same_ir(const char *runtime, const char *output, const char *saved);

static bool format_preset(char text[CONFIG_BYTES], const struct chain *c, const char *ir, bool checkpoint)
{
    FILE *out = fmemopen(text, CONFIG_BYTES, "w");
    if (!out) return false;
    /* A named chain with a built-in must not export a device's hidden Custom. */
    bool custom = checkpoint || !c->curve;
    fprintf(out, "version=1\ntrim_enabled=%d\neq_enabled=%d\nir_enabled=%d\n"
            "trim=%.9g\npreamp_db=%.9g\nbands=%s\ngraphic_enabled=%d\ngraphic_preamp_db=%.9g\ngraphic_bands=%s\n",
            !!(c->enabled & (1u << TRIM)), !!(c->enabled & (1u << EQ)), !!(c->enabled & (1u << IR)),
            c->trim, c->preamp_db, c->bands, c->graphic_enabled,
            custom ? c->graphic_preamp_db : 0, custom ? c->graphic_bands : "");
    if (c->curve) fprintf(out, "graphic_preset=%s\n", c->curve->id);
    fprintf(out, "impulse=%s\nimpulse_name=%s\n", ir, c->impulse_name);
    if (*ir && c->ir_mix != 100) fprintf(out, "ir_mix=%u\n", c->ir_mix);
    if (c->crossfeed)
        fprintf(out, "crossfeed_enabled=%d\ncrossfeed_profile=%s\n",
                !!(c->enabled & (1u << CROSSFEED)), crossfeed_name(c->crossfeed));
    if (*c->stereo)
        fprintf(out, "stereo_enabled=%d\nstereo_settings=%s\n", !!(c->enabled & (1u << STEREO)), c->stereo);
    if (c->limiter_set)
        fprintf(out, "limiter_enabled=%d\nlimiter_db=%.1f\n", !!(c->enabled & (1u << LIMITER)), c->limiter_db);
    if (c->bass_db)
        fprintf(out, "bass_enabled=%d\nbass_db=%u\n", !!(c->enabled & (1u << BASS)), c->bass_db);
    if (c->compression_db)
        fprintf(out, "compression_enabled=%d\ncompression_db=%d\n", !!(c->enabled & (1u << COMPRESSION)), c->compression_db);
    if (c->warmth_set)
        fprintf(out, "warmth_enabled=%d\nwarmth_db=%d\n", c->warmth_enabled, c->warmth_db);
    if (checkpoint) fprintf(out, "preset=%s\nbypass=%d\n", c->preset, c->bypass);
    return finish_text(out, CONFIG_BYTES);
}

static bool write_preset(const char *name, const struct chain *c, unsigned flags)
{
    if (!name && !configured(c))
        return true;
    if ((name && !valid_name(name, "")) || !valid_chain(c))
        return false;
    const char *output = name ? NULL : c->output;
    int dir = output_dir(name ? PRESETS : CONFIG, output, flags != RENAME_EXCHANGE), data = -1;
    if (dir < 0)
        return false;
    char file[FILE_BYTES] = CHECKPOINT, path[64], text[CONFIG_BYTES];
    if (name)
        snprintf(file, sizeof file, "%s.conf", name);
    struct chain previous = {0};
    bool retire = flags == RENAME_EXCHANGE || (!name && read_config(dir, file, &previous, true));
    bool ok = false;
    if (flags == RENAME_EXCHANGE && !editable(dir, file, &previous))
        goto done;
    const char *ir = "";
    if (*c->impulse && retire && *previous.impulse && same_ir(c->impulse, output, previous.impulse))
        ir = previous.impulse;
    else if (*c->impulse) {
        data = output_dir(IMPULSES, output, true);
        if (data < 0)
            goto done;
        snprintf(path, sizeof path, "/proc/self/fd/%d/ir-XXXXXX", data);
        if (!copy_ir(open_private(AT_FDCWD, c->impulse, NULL), path))
            goto done;
        ir = strrchr(path, '/') + 1;
    }
    ok = format_preset(text, c, ir, !name) && publish_private(dir, file, text, flags);
    if (!ok && data >= 0)
        unlink(path);
    if (ok && retire && !spa_streq(previous.impulse, ir))
        retire_ir(dir, previous.impulse, output);
done:
    if (data >= 0)
        close(data);
    close(dir);
    return ok;
}

bool save_preset(const char *name, const struct chain *c)
{
    return write_preset(name, c, name ? RENAME_NOREPLACE : 0);
}

bool replace_preset(const char *name, const struct chain *c)
{
    return name && write_preset(name, c, RENAME_EXCHANGE);
}

static bool change_name(const char *from, const char *to)
{
    if (!valid_name(from, "") || (to && !valid_name(to, "")))
        return false;
    int dir = store_dir(PRESETS, false);
    if (dir < 0)
        return false;
    char file[FILE_BYTES], target[FILE_BYTES];
    snprintf(file, sizeof file, "%s.conf", from);
    struct chain old = {0};
    bool ok = editable(dir, file, &old);
    if (ok && to) {
        snprintf(target, sizeof target, "%s.conf", to);
        ok = renameat2(dir, file, dir, target, RENAME_NOREPLACE) == 0;
    } else if (ok) {
        ok = unlinkat(dir, file, 0) == 0;
        if (ok)
            retire_ir(dir, old.impulse, NULL);
    }
    close(dir);
    return ok;
}

bool rename_preset(const char *from, const char *to)
{
    return to && change_name(from, to);
}

bool delete_preset(const char *name)
{
    return change_name(name, NULL);
}

static bool read_preset(const char *name, struct chain *c)
{
    if (name && !valid_name(name, ""))
        return false;
    int dir = output_dir(name ? PRESETS : CONFIG, name ? NULL : c->output, false);
    if (dir < 0)
        return false;
    char file[FILE_BYTES] = CHECKPOINT;
    if (name)
        snprintf(file, sizeof file, "%s.conf", name);
    bool ok = read_config(dir, file, c, !name);
    close(dir);
    if (ok && name)
        strcpy(c->preset, name);
    return ok;
}

bool preset_matches(const struct chain *c)
{
    struct chain base = {0};
    if (!*c->preset || !valid_metadata(c) || !read_preset(c->preset, &base) ||
        base.enabled != c->enabled || base.trim != c->trim || base.preamp_db != c->preamp_db ||
        base.ir_mix != c->ir_mix || !spa_streq(base.bands, c->bands) ||
        base.graphic_enabled != c->graphic_enabled || base.curve != c->curve ||
        base.warmth_enabled != c->warmth_enabled || selected_warmth(&base) != selected_warmth(c) ||
        (!c->curve && (base.graphic_preamp_db != c->graphic_preamp_db || !spa_streq(base.graphic_bands, c->graphic_bands))) ||
        selected_crossfeed(&base) != selected_crossfeed(c) || selected_ceiling(&base) != selected_ceiling(c) ||
        selected_bass(&base) != selected_bass(c) || selected_compression(&base) != selected_compression(c) ||
        !spa_streq(*base.stereo ? base.stereo : STEREO_NEUTRAL, *c->stereo ? c->stereo : STEREO_NEUTRAL))
        return false;
    if (!*base.impulse || !*c->impulse)
        return !*base.impulse && !*c->impulse;
    return same_ir(c->impulse, NULL, base.impulse);
}

static bool same_ir(const char *runtime, const char *output, const char *saved)
{
    off_t left, size;
    int fd = open_private(AT_FDCWD, runtime, &left);
    if (fd < 0)
        return false;
    int other = stored_ir(output, saved, &size);
    bool same = other >= 0 && left > 0 && left <= IR_BYTES && left == size;
    while (same && left > 0) {
        char x[8192], y[8192];
        ssize_t n = SPA_MIN(left, (off_t)sizeof x);
        same = read(fd, x, n) == n && read(other, y, n) == n && !memcmp(x, y, n);
        left -= n;
    }
    if (other >= 0) close(other);
    close(fd);
    return same;
}

bool load_preset(const char *name, struct chain *c)
{
    if (!name && (configured(c) || c->enabled || c->preamp_db))
        return false;
    struct chain next = {.bypass = c->bypass};
    memcpy(next.output, c->output, sizeof next.output);
    if (!read_preset(name, &next))
        return false;
    if (name && next.curve) {
        strcpy(next.graphic_bands, c->graphic_bands);
        next.graphic_preamp_db = c->graphic_preamp_db;
    }
    if (*next.impulse) {
        int fd = stored_ir(name ? NULL : c->output, next.impulse, NULL);
        strcpy(next.impulse, "ir-XXXXXX");
        if (!copy_ir(fd, next.impulse))
            return false;
    }
    *c = next;
    return true;
}

/* Keep the guard independent of best-effort preset and scope updates.
 * Only absence means off by default; a damaged file must not disable it. */
static const char *const guard_states[] = { "disabled\n", "enabled\n" };

int bypass_guard(void)
{
    int dir = store_dir(CONFIG, false);
    if (dir < 0) return errno == ENOENT ? 0 : -1;
    char text[CONFIG_BYTES];
    int state = -1;
    if (read_private_text(dir, BYPASS_GUARD, text)) {
        for (int i = 0; i < 2; i++)
            if (spa_streq(text, guard_states[i])) state = i;
    } else if (fstatat(dir, BYPASS_GUARD, &(struct stat){0}, AT_SYMLINK_NOFOLLOW) < 0 && errno == ENOENT)
        state = 0;
    close(dir);
    return state;
}

bool configure_guard(const char *command)
{
    int state;
    if (spa_streq(command, "status")) {
        state = bypass_guard();
        if (state < 0) {
            fputs("tonewoodctl: could not read the bypass guard setting\n", stderr);
            return false;
        }
    } else if (spa_streq(command, "enable") || spa_streq(command, "disable")) {
        state = spa_streq(command, "enable");
        int dir = store_dir(CONFIG, true);
        bool ok = dir >= 0 && publish_private(dir, BYPASS_GUARD, guard_states[state], 0);
        if (dir >= 0) close(dir);
        if (!ok) {
            fputs("tonewoodctl: could not save the bypass guard setting\n", stderr);
            return false;
        }
    } else {
        fputs("usage: tonewoodctl bypass-guard status|enable|disable\n", stderr);
        return false;
    }
    return fputs(guard_states[state], stdout) >= 0 && !fflush(stdout);
}

struct preferences {
    const char *mode;
    char preset[PRESET_NAME_BYTES + 1];
    bool unreadable;
};

static struct preferences preferences(int dir)
{
    struct preferences p = {.mode = "explicit"};
    char buf[CONFIG_BYTES], *text = buf;
    int status = dir < 0 ? -1 : read_text(dir, PREFERENCES, buf);
    p.unreadable = status < 0;
    if (status != 1 || !spa_streq(strsep(&text, "\n"), "version=1"))
        return p;
    const char *mode = field(&text, "mode="), *name = field(&text, "last_preset=");
    if ((!spa_streq(mode, "device") && !spa_streq(mode, "explicit")) ||
        !name || (*name && !valid_name(name, "")) || (text && *text))
        return p;
    if (spa_streq(mode, "device"))
        p.mode = "device";
    strcpy(p.preset, name);
    return p;
}

void remember(const char *mode, const char *preset)
{
    int dir = store_dir(CONFIG, true);
    struct preferences p = preferences(dir);
    char text[CONFIG_BYTES];
    int n = snprintf(text, sizeof text, "version=1\nmode=%s\nlast_preset=%s\n",
                     mode ? mode : p.mode, preset ? preset : p.preset);
    if (p.unreadable || n <= 0 || (size_t)n >= sizeof text || !publish_private(dir, PREFERENCES, text, 0))
        fputs("tonewoodctl: could not save preferences\n", stderr);
    if (dir >= 0)
        close(dir);
}

void print_preferences(const char *output)
{
    int dir = store_dir(CONFIG, false);
    struct preferences p = preferences(dir);
    if (dir >= 0) close(dir);
    dir = output_dir(CONFIG, output, false);
    bool last = dir >= 0 && read_config(dir, CHECKPOINT, &(struct chain){0}, true);
    printf("preferred_mode\t%s\nlast_preset\t%s\nlast_settings\t%d\n", p.mode, p.preset, last);
    if (dir >= 0)
        close(dir);
}

static bool scan_presets(int dir, const char *prefix, const char *unused)
{
    DIR *d = fdopendir(dir);
    if (!d) {
        close(dir);
        return false;
    }
    bool ok = true;
    while (ok) {
        errno = 0;
        struct dirent *entry = readdir(d);
        if (!entry) {
            ok = !errno;
            break;
        }
        const char *file = entry->d_name;
        if (!valid_name(file, ".conf"))
            continue;
        struct chain c = {0};
        bool valid = read_config(dir, file, &c, false);
        if (unused)
            ok = valid && !spa_streq(unused, c.impulse);
        else if (valid)
            ok = printf("%s%.*s\n", prefix, (int)strlen(file) - 5, file) >= 0;
    }
    return closedir(d) == 0 && ok;
}

bool list_presets(const char *prefix)
{
    int dir = store_dir(PRESETS, false);
    return dir < 0 ? errno == ENOENT : scan_presets(dir, prefix, NULL);
}
