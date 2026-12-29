#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "coffee.h"
/* The Home Assistant link (hub_ha.c): connect, auth, ping, reconnect, self-repair. What it subscribes to and how
   messages map to the model live in coffee_parse.c (the coffee_* hooks below). */
void hub_ha_start(const char *url, const char *token);
/* hub_start.c: starts the backend of S.mode (1 HA, 2 direct, 0 none); the HA address and token come from S, or from
   these (panel.conf) when S has none. A mode-0 panel with both set is an older HA setup: Home Assistant. */
void hub_backend_start(const char *conf_url, const char *conf_token);
void hub_ha_net_up(void); /* net.c: Wi-Fi has an address */
void hub_ha_stats(void);
typedef struct {
    bool connected;
    int64_t since_ms; /* model_now_ms() of the last connect or loss, 0 = not connected since boot */
    int64_t heard_ms; /* model_now_ms() of HA's last message, 0 = none since boot */
    int connects, losses, errors, rtt_last, rtt_avg, pings_lost, pings_in_row;
    char error[64]; /* why the last attempt failed, "" when it did not */
} hub_ha_status_t;
void hub_ha_status(hub_ha_status_t *st);
void hub_ha_reconnect(void); /* diag.c: a new client, in case this one is stuck */
/* diag.c POST /test: the failures the panel must recover from, made without touching HA. "ha_close": HA closes the
   socket, as when it restarts. "ha_deaf": HA's answers to pings are ignored until the next connection. */
bool hub_ha_test(const char *what);

/* Sends msg (an object without "id") to HA from the link's task, which gives it its id when it sends it, so ids reach
   HA in increasing order (HA refuses a lower one). Returns >= 0 when queued; returns -1 and sends
   nothing while not authenticated. Takes msg in every case. A message still waiting when the link drops is
   discarded, never sent on a later connection. kind (>= 0) comes back in coffee_on_result. */
int hub_ha_call(cJSON *msg, int kind);

/* Hooks the link calls (coffee_parse.c), in the link's task with the model lock held. */
cJSON *coffee_entity_list(void);                   /* array of entity ids for subscribe_entities; the link frees it */
void coffee_on_event(const cJSON *event);          /* the "event" object of a subscribe_entities message */
void coffee_on_result(int kind, const cJSON *result); /* answer to hub_ha_call; result NULL when HA refused the call */
void coffee_on_link(bool up);                      /* true after auth and subscribe, false when the link is lost */
bool coffee_has_package(void);                     /* an entity of the HA package was seen */
/* HA's first snapshot had no package entity: counts, history and maintenance come from the local store (store.c) */
bool coffee_local_store(void);
/* The link's task, every second (internal-RAM stack): a drink in flight (hub_coffee_tick) and, in local-store mode,
   the store's once-a-minute status. Takes the model lock. */
void coffee_on_second(void);

/* ha_discovery.c, model lock held: which entities are the machine's. */
cJSON *ha_disc_request(void);                      /* the entity registry request, sent before subscribing */
void ha_disc_registry(const cJSON *result);        /* its answer; NULL when refused: the prefix stays */
void ha_disc_snapshot(const cJSON *add, bool first); /* the role entities HA has: rc_avail, can_power, can_stop */
size_t ha_disc_json(char *buf, size_t n);          /* backend_t.discovery_json; takes the model lock */

/* Result kinds passed to hub_ha_call and back to coffee_on_result. */
enum { K_CALL, K_STATS_7D, K_STATS_30D, K_STATS_12M, K_REGISTRY };
/* hub_coffee.c, BACKEND_HA: hub_coffee_start selects it (backend_select); call once, next to hub_ha_start. */
void hub_coffee_start(void);
bool hub_coffee_send(const coffee_cmd_t *c);
/* Advances a drink in flight (power on and wait, select then Play/Pause, the busy flag and its timeouts). Called
   after every status change (coffee_parse.c) and every second by the link's task (coffee_on_second); takes the
   model lock. */
void hub_coffee_tick(void);
