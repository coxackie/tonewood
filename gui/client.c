#include "client.h"
#include <math.h>

GSubprocess *start_controller(const char *first, const char *second, const char *third, const char *fourth, GError **error)
{
    g_autofree char *exe = g_file_read_link("/proc/self/exe", error);
    if (!exe)
        return NULL;
    g_autofree char *dir = g_path_get_dirname(exe);
    g_autofree char *path = g_build_filename(dir, "tonewoodctl", NULL);
    const char *argv[] = { path, first, second, third, fourth, NULL };
    GSubprocessFlags flags = G_SUBPROCESS_FLAGS_STDOUT_PIPE;
    if (!g_str_equal(first, "watch"))
        flags |= G_SUBPROCESS_FLAGS_STDERR_PIPE;
    return g_subprocess_newv(argv, flags, error);
}

void free_snapshot(struct snapshot *s)
{
    g_hash_table_unref(s->fields);
    g_hash_table_unref(s->outputs);
    g_ptr_array_unref(s->presets);
    g_strfreev(s->records);
    g_clear_pointer(&s->bands, g_ptr_array_unref);
    g_clear_pointer(&s->graphic_bands, g_ptr_array_unref);
    g_free(s);
}

const char *field(const struct snapshot *s, const char *key)
{
    const char *value = s ? g_hash_table_lookup(s->fields, key) : NULL;
    return value ? value : "";
}

gboolean enabled(const struct snapshot *s, const char *key)
{
    return g_str_equal(field(s, key), "1");
}

static gboolean digits(const char *text)
{
    return *text && !text[strspn(text, "0123456789")];
}

static gboolean token(const char *text)
{
    size_t n = strspn(text, "0123456789");
    return n && text[n] == ':' && digits(text + n + 1);
}

static double numeric(const char *text)
{
    char *end;
    double value = g_ascii_strtod(text, &end);
    return end != text && !*end ? value : NAN;
}

/* Never open a truncated or silently clamped draft. Only the graphic field
 * has a fixed layout; a matching set of parametric peaks is still parametric. */
static GPtrArray *read_bands(const struct snapshot *s, gboolean graphic)
{
    const char *bands = g_hash_table_lookup(s->fields, graphic ? "graphic_bands" : "bands");
    double preamp = numeric(field(s, graphic ? "graphic_preamp_db" : "preamp_db"));
    if (!bands || !(preamp >= -24 && preamp <= 0) ||
        (!*bands && (preamp != 0 || enabled(s, graphic ? "graphic" : "eq"))))
        return NULL;
    g_auto(GStrv) rows = g_strsplit(bands, ",", MAX_BANDS + 1);
    guint count = g_strv_length(rows);
    if (count > MAX_BANDS || (graphic && count && count != GRAPHIC_BANDS))
        return NULL;
    g_autoptr(GPtrArray) filters = g_ptr_array_new_with_free_func((GDestroyNotify)g_strfreev);
    gboolean rounded = FALSE;
    for (guint i = 0; i < count; i++) {
        char **f = g_strsplit(rows[i], ":", 4);
        g_ptr_array_add(filters, f);
        if (g_strv_length(f) != 4)
            return NULL;
        double hz = numeric(f[1]), db = numeric(f[2]), q = numeric(f[3]);
        if (graphic) {
            if (!i) rounded = hz == 31;
            if (!graphic_band(i, rounded, f[0], hz, db, q))
                return NULL;
        } else if (!valid_band(band_shape(f[0]), hz, db, q)) {
            return NULL;
        }
    }
    return g_steal_pointer(&filters);
}

static gboolean complete(struct snapshot *s)
{
    if (!g_str_equal(field(s, "version"), "1"))
        return FALSE;
    const char *route = field(s, "route"), *target = g_hash_table_lookup(s->fields, "target");
    if (g_str_equal(route, "inactive"))
        return TRUE;
    const char *mode = field(s, "mode"), *check = field(s, "check");
    if (!token(route) || !target || !*mode || !*field(s, "rate"))
        return FALSE;
    gboolean restart = enabled(s, "restart_required");
    gboolean missing = g_str_equal(check, "unavailable") && enabled(s, "recovery");
    if (restart && !missing)
        return FALSE;
    if (g_str_equal(mode, "follow")) {
        const char *state = field(s, "follow"), *binding = field(s, "binding");
        static const char *const unavailable[] = {
            "waiting", "unsupported", "conflict", "failed", "switching", "verifying", "linking", NULL
        };
        if (g_strv_contains(unavailable, state))
            return missing && (!*target || token(target));
        size_t n = strlen(route);
        if (!g_str_has_prefix(binding, route) || binding[n] != ':' || !digits(binding + n + 1))
            return FALSE;
        /* The sink can start before Follow leaves pending. Only the route remains usable. */
        gboolean pending = g_str_equal(state, "pending");
        if (pending && missing)
            return !*target || token(target);
        if (restart)
            return token(target) && g_str_equal(state, "ready");
        if (!g_str_equal(state, "ready") && !(pending && g_str_equal(check, "pending")))
            return FALSE;
    } else if (missing) {
        return token(target);
    }
    if (!token(target))
        return FALSE;
    if (!g_str_equal(check, "pending") && !g_str_equal(check, "cached"))
        return FALSE;
    const char *flags[] = { "bypass", "recovery", "trim", "eq", "graphic", "ir" };
    for (unsigned i = 0; i < G_N_ELEMENTS(flags); i++) {
        const char *value = field(s, flags[i]);
        if (!g_str_equal(value, "0") && !g_str_equal(value, "1"))
            return FALSE;
    }
    s->bands = read_bands(s, FALSE);
    s->graphic_bands = read_bands(s, TRUE);
    return s->bands && s->graphic_bands && *field(s, "trim_scale") && g_hash_table_contains(s->fields, "impulse");
}

static int compare_presets(gconstpointer a, gconstpointer b)
{
    int order = g_ascii_strcasecmp(a, b);
    return order ? order : strcmp(a, b);
}

struct snapshot *parse_snapshot(const char *text)
{
    if (!text || !g_str_has_suffix(text, "\n"))
        return NULL;
    struct snapshot *s = g_new0(struct snapshot, 1);
    /* Fields and output labels borrow storage from the split records. */
    s->records = g_strsplit(text, "\n", -1);
    s->fields = g_hash_table_new(g_str_hash, g_str_equal);
    s->outputs = g_hash_table_new(g_str_hash, g_str_equal);
    s->presets = g_ptr_array_new();
    for (char **p = s->records; p[1]; p++) {
        char *key = *p, *value = strchr(key, '\t');
        if (!value || value == key)
            goto invalid;
        *value++ = 0;
        if (g_str_equal(key, "output")) {
            char *label = strchr(value, '\t');
            if (!label)
                goto invalid;
            *label++ = 0;
            if (!token(value) || !*label || !g_hash_table_insert(s->outputs, value, label))
                goto invalid;
        } else if (g_str_equal(key, "preset")) {
            g_ptr_array_add(s->presets, value);
        } else if (!g_hash_table_insert(s->fields, key, value)) {
            goto invalid;
        }
    }
    if (complete(s)) {
        g_ptr_array_sort_values(s->presets, compare_presets);
        const char *flag = field(s, "stereo");
        s->has_stereo = *field(s, "bypass") && (g_str_equal(flag, "0") || g_str_equal(flag, "1")) &&
                        parse_stereo(field(s, "stereo_settings"), &s->stereo);
        return s;
    }
invalid:
    free_snapshot(s);
    return NULL;
}
