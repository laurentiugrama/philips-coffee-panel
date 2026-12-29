/* The panel's Home Assistant logic (coffee_parse.c, ha_discovery.c, hub_coffee.c, store.c) on the host, driven by
   tools/test_ha/panel_bridge.py over stdin/stdout, one JSON message per line. The bridge owns the websocket and the
   auth; this program does what hub_ha.c does after auth_ok: the entity registry, then subscribe_entities.
   In:  HA's messages ("result", "event"), plus {"type":"auth_ok"}, {"type":"tick","ms":N},
        {"type":"cmd","cmd":C,"arg":N} (C: 0 drink, 1 power, 2 maint, 3 stop, 4 chart) and {"type":"dump"}.
   Out: messages for HA (with "id", increasing), and {"panel":...} answers to dump and cmd, which the bridge keeps. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "backend.h"
#include "hub.h"
#include "roles.h"
#include "settings.h"

void stub_set_now_ms(int64_t ms);
static int s_next = 1; /* as hub_ha.c: ids in the order the messages go out */
static struct { int id, kind; } s_calls[32];
static int s_pos;
static bool s_up;

static void out(cJSON *m)
{
    char *t = cJSON_PrintUnformatted(m);
    printf("%s\n", t);
    fflush(stdout);
    free(t);
}

int hub_ha_call(cJSON *msg, int kind)
{
    if (!s_up) { cJSON_Delete(msg); return -1; }
    int id = s_next++;
    cJSON_AddNumberToObject(msg, "id", id);
    s_calls[s_pos].id = id;
    s_calls[s_pos].kind = kind;
    s_pos = (s_pos + 1) % 32;
    out(msg);
    cJSON_Delete(msg);
    return id;
}

static void subscribe(const cJSON *registry)
{
    coffee_on_result(K_REGISTRY, registry);
    cJSON *m = cJSON_CreateObject();
    cJSON_AddNumberToObject(m, "id", s_next++);
    cJSON_AddStringToObject(m, "type", "subscribe_entities");
    cJSON_AddItemToObject(m, "entity_ids", coffee_entity_list());
    out(m);
    cJSON_Delete(m);
    coffee_on_link(true);
}

static void dump(void)
{
    cJSON *p = cJSON_CreateObject(), *m = cJSON_AddObjectToObject(p, "panel");
    cJSON_AddStringToObject(m, "prefix", roles_prefix());
    cJSON_AddStringToObject(m, "status", M.status);
    cJSON_AddBoolToObject(m, "link_up", M.link_up);
    cJSON_AddBoolToObject(m, "snapshot", M.snapshot);
    cJSON_AddBoolToObject(m, "busy", M.script_busy);
    cJSON_AddBoolToObject(m, "has_history", BACKEND_HA.has_history());
    cJSON_AddBoolToObject(m, "local_store", coffee_local_store());
    cJSON_AddBoolToObject(m, "can_power", M.can_power);
    cJSON_AddBoolToObject(m, "can_stop", M.can_stop);
    cJSON_AddStringToObject(m, "alert", M.alert);
    cJSON *a = cJSON_AddArrayToObject(m, "rc_avail");
    for (int r = 0; r < RC_COUNT; r++) cJSON_AddItemToArray(a, cJSON_CreateBool(M.rc_avail[r]));
    cJSON *t = cJSON_AddArrayToObject(m, "today"), *tot = cJSON_AddArrayToObject(m, "total");
    for (int d = 0; d < DR_COUNT; d++) {
        cJSON_AddItemToArray(t, cJSON_CreateNumber(M.today[d]));
        cJSON_AddItemToArray(tot, cJSON_CreateNumber(M.total[d]));
    }
    const chart_t *c = &M.chart[PER_7D];
    cJSON_AddBoolToObject(m, "chart7_valid", c->valid);
    cJSON *bars = cJSON_AddArrayToObject(m, "chart7");
    for (int i = 0; c->valid && i < c->n; i++) {
        int sum = 0;
        for (int d = 0; d < DR_COUNT; d++) sum += c->v[i][d];
        cJSON_AddItemToArray(bars, cJSON_CreateNumber(sum));
    }
    static char js[8192];
    size_t n = BACKEND_HA.discovery_json(js, sizeof js);
    cJSON_AddItemToObject(m, "discovery", n ? cJSON_Parse(js) : cJSON_CreateNull());
    out(p);
    cJSON_Delete(p);
}

int main(void)
{
    static char line[1 << 20];
    model_init();
    settings_set_controls(true);
    hub_coffee_start();
    while (fgets(line, sizeof line, stdin)) {
        cJSON *msg = cJSON_Parse(line);
        if (!msg) continue;
        const cJSON *ty = cJSON_GetObjectItem(msg, "type");
        const char *t = cJSON_IsString(ty) ? ty->valuestring : "";
        if (!strcmp(t, "auth_ok")) {
            s_up = true;
            if (hub_ha_call(ha_disc_request(), K_REGISTRY) < 0) subscribe(NULL);
        } else if (!strcmp(t, "result")) {
            int id = cJSON_GetObjectItem(msg, "id")->valueint;
            bool ok = cJSON_IsTrue(cJSON_GetObjectItem(msg, "success"));
            const cJSON *res = cJSON_GetObjectItem(msg, "result");
            static cJSON none = {.type = cJSON_NULL};
            for (int i = 0; i < 32; i++) {
                if (s_calls[i].id != id) continue;
                s_calls[i].id = 0;
                if (s_calls[i].kind == K_REGISTRY) subscribe(ok ? res : NULL);
                else coffee_on_result(s_calls[i].kind, ok ? (res ? res : &none) : NULL);
            }
        } else if (!strcmp(t, "event")) {
            coffee_on_event(cJSON_GetObjectItem(msg, "event"));
        } else if (!strcmp(t, "tick")) {
            stub_set_now_ms((int64_t)cJSON_GetObjectItem(msg, "ms")->valuedouble);
            coffee_on_second();
        } else if (!strcmp(t, "cmd")) {
            coffee_cmd_t c = {(cmd_type_t)cJSON_GetObjectItem(msg, "cmd")->valueint, cJSON_GetObjectItem(msg, "arg")->valueint};
            bool ok = coffee_send(&c);
            cJSON *p = cJSON_CreateObject();
            cJSON_AddBoolToObject(cJSON_AddObjectToObject(p, "panel"), "sent", ok);
            out(p);
            cJSON_Delete(p);
        } else if (!strcmp(t, "dump")) {
            dump();
        }
        cJSON_Delete(msg);
    }
    return 0;
}
