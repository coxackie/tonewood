#pragma once
#include "test.h"
#include <json-c/json.h>

#define SINK "test.destination"
#define SPARE "test.spare"
#define EFFECT "tonewood"
#define OUT "tonewood.out"
#define PLAY "test.play"
#define REC "test.rec"

typedef struct json_object Json;
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Json, json_object_put)
#define EACH_OBJECT(g, obj) for (size_t i_##obj = 0; i_##obj < json_object_array_length(g); ++i_##obj) \
    for (Json *obj = json_object_array_get_idx(g, i_##obj); obj; obj = NULL)
/* Only graph() owns its result. Other JSON and property pointers borrow from it. */
Json *graph(void);
Json *at(Json *obj, const char *pointer);
const char *text(Json *obj, const char *pointer);
int64_t number(Json *obj, const char *pointer);
bool kind(Json *obj, const char *type); /* e.g. "Port" */
Json *object_id(Json *g, int id);
Json *node(Json *g, const char *name);
int id_of(Json *obj);
int64_t serial(Json *obj);
unsigned cookie(Json *g);
const char *default_output(Json *g);
Json *param(Json *node, const char *name);
int links(Json *g, const char *src, const char *dst); /* NULL wildcard */
bool stereo(Json *g, const char *src, const char *dst); /* exclusive, correct channels */
bool running(Json *g, const char *name);
char *link_signature(Json *g); /* owned; all endpoint names and link serials, sorted */
char *current_links(void); /* owned signature of a fresh graph */
int port_id(Json *g, const char *name, const char *dir, const char *channel, bool monitor);
void link_ports(int out, int in);

typedef struct { int id; int64_t serial; } Device;
Device add_sink(const char *name, int priority, const char *props); /* NULL props: virtual */
void select_sink(Device device);
void destroy_id(int id);
bool has_node(const char *name);
bool is_default(const char *name);
bool is_routed(void); /* only two links OUT -> SINK */
pid_t host_pid(void); /* verify peer executable */
char *destination(void); /* owned; single SINK, checked against list */
pid_t start_server(int rate);
pid_t start_policy(void);
void check_clean(void);
typedef struct { pid_t server, policy; } Session;
Session session(int rate); /* server, policy and SINK as default */
void end_session(Session s);
char *activate(void); /* owned; --device, single SINK */
void deactivate(const char *route); /* also check_clean */
void force_clock(const char *key, int value);
void driver(int rate, int quantum);
void change_slots(const char *params_json); /* flat params array JSON */
void change_graph(int slot, const char *graph_json); /* NULL removes */
