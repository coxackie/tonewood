#define _GNU_SOURCE
#include "applications.h"
#include <pipewire/extensions/metadata.h>
#include <stdio.h>
#include <wchar.h>
#include <wctype.h>

/* Safe as a single plain-text field and (for identities) a WirePlumber state key. */
static bool text(const char *s)
{
    if (!s || !*s || strlen(s) > 255) return false;
    mbstate_t state = {0};
    while (*s) {
        wchar_t c;
        size_t n = mbrtowc(&c, s, MB_CUR_MAX, &state);
        if (n > MB_CUR_MAX || !iswprint(c)) return false;
        s += n;
    }
    return true;
}

static bool identity(const char *s)
{
    return text(s) && !strpbrk(s, "=[]\\") && s[strlen(s) - 1] != ' ';
}

/* The registry alone doesn't publish application.id or application.process.binary. */
static void stream_info(void *data, const struct pw_node_info *info)
{
    struct applications *apps = data;
    const struct spa_dict *p = info->props;
    if (!p || spa_dict_lookup(p, PW_KEY_NODE_LINK_GROUP)) return;
    const char *id = spa_dict_lookup(p, PW_KEY_APP_ID);
    const char *binary = spa_dict_lookup(p, PW_KEY_APP_PROCESS_BINARY);
    const char *name = spa_dict_lookup(p, PW_KEY_APP_NAME);
    const char *value = id ? id : binary ? binary : name;
    if (!identity(value)) return;
    char key[264];
    snprintf(key, sizeof key, "%s:%s", id ? "id" : binary ? "binary" : "name", value);
    if (pw_properties_set(apps->active, key, text(name) ? name : value) < 0) apps->failed = true;
}

static int changed(void *data, uint32_t subject, const char *key, const char *type, const char *value)
{
    struct applications *apps = data;
    (void)type;
    if (subject != PW_ID_CORE) return 0;
    if (!key) pw_properties_clear(apps->excluded);
    else if (spa_strstartswith(key, "id:") || spa_strstartswith(key, "binary:") || spa_strstartswith(key, "name:")) {
        const char *id = strchr(key, ':') + 1;
        if (identity(id) && pw_properties_set(apps->excluded, key, !value || text(value) ? value : id) < 0)
            apps->failed = true;
    }
    return 0;
}

static void added(void *data, uint32_t id, uint32_t permissions, const char *type,
                  uint32_t version, const struct spa_dict *props)
{
    struct applications *apps = data;
    if (!props || !PW_PERM_IS_R(permissions) || !PW_PERM_IS_X(permissions)) return;
    if (spa_streq(type, PW_TYPE_INTERFACE_Metadata) &&
        spa_streq(spa_dict_lookup(props, PW_KEY_METADATA_NAME), "tonewood-exclusions")) {
        static const struct pw_metadata_events events = {.version = PW_VERSION_METADATA_EVENTS, .property = changed};
        if (apps->metadata || !PW_PERM_IS_W(permissions) || version < PW_VERSION_METADATA ||
            !spa_streq(spa_dict_lookup(props, "wireplumber.state"), "true")) {
            apps->failed = true;
            return;
        }
        apps->id = id;
        apps->metadata = pw_registry_bind(apps->registry, id, type, PW_VERSION_METADATA, 0);
        if (!apps->metadata || pw_metadata_add_listener(apps->metadata, &apps->changes, &events, apps) < 0)
            apps->failed = true;
    } else if (spa_streq(type, PW_TYPE_INTERFACE_Node) &&
               spa_streq(spa_dict_lookup(props, PW_KEY_MEDIA_CLASS), "Stream/Output/Audio")) {
        static const struct pw_node_events events = {.version = PW_VERSION_NODE_EVENTS, .info = stream_info};
        struct pw_node *node = pw_registry_bind(apps->registry, id, type,
                                                SPA_MIN(version, (uint32_t)PW_VERSION_NODE), sizeof(struct spa_hook));
        if (!node || pw_node_add_listener(node, pw_proxy_get_user_data((struct pw_proxy *)node), &events, apps) < 0)
            apps->failed = true;
    }
}

static void removed(void *data, uint32_t id)
{
    struct applications *apps = data;
    if (apps->metadata && apps->id == id) apps->failed = true;
}

bool applications_bind(struct applications *apps, struct pw_registry *registry)
{
    static const struct pw_registry_events events = {
        .version = PW_VERSION_REGISTRY_EVENTS, .global = added, .global_remove = removed,
    };
    apps->registry = registry;
    apps->active = pw_properties_new(NULL, NULL);
    apps->excluded = pw_properties_new(NULL, NULL);
    return apps->active && apps->excluded && pw_registry_add_listener(registry, &apps->globals, &events, apps) >= 0;
}

bool applications_request(struct applications *apps, int argc, char **argv)
{
    if (apps->failed || !apps->metadata) {
        fputs("WirePlumber exclusion policy unavailable. Check the installation and sign in again.\n", stderr);
        return false;
    }
    if (argc == 2) return true;
    if (argc != 4 || (!spa_streq(argv[2], "exclude") && !spa_streq(argv[2], "restore"))) return false;
    const char *key = argv[3], *label = pw_properties_get(apps->active, key);
    bool exclude = spa_streq(argv[2], "exclude");
    bool saved = pw_properties_get(apps->excluded, key) != NULL;
    if (!label && !saved) return false;
    return saved == exclude || pw_metadata_set_property(apps->metadata, PW_ID_CORE, key, "Spa:String", exclude ? label : NULL) >= 0;
}

bool applications_print(struct applications *apps)
{
    if (apps->failed || pw_properties_add(apps->active, &apps->excluded->dict) < 0) return false;
    spa_dict_qsort(&apps->active->dict);
    const struct spa_dict_item *item;
    spa_dict_for_each(item, &apps->active->dict)
        printf("%d\t%s\t%s\n", pw_properties_get(apps->excluded, item->key) != NULL, item->key, item->value);
    return !fflush(stdout) && !ferror(stdout);
}
