#include "hub.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#define RX_MAX (256 * 1024)
#define K_SUBSCRIBE (-2) /* out_t.kind of the subscription: sent by the link's task like a call, not tracked */
#define PING_MS 10000
#define PING_SLOW_MS 300
#define PING_MISSES 3 /* HA silent for 30 s on an open socket: a new connection */
#define STR_(x) #x
#define STR(x) STR_(x)
static const char *TAG = "hub_ha";
#define QUEUE_LEN 8
/* a message from hub_ha_call waiting for the link's task; dropped if the connection it was made on is gone */
typedef struct {
    cJSON *msg;
    int id, kind;
    uint32_t link;
} out_t;
typedef struct {
    int id, kind;
    int64_t sent;
} call_t;
static esp_websocket_client_handle_t s_ws;
static QueueHandle_t s_queue;
static char *s_token;
static char *s_rx;
static int s_next_id = 1;
static volatile uint32_t s_link_gen; /* counts authenticated connections */
static call_t s_calls[16];
static int s_call_pos;
static volatile bool s_authed, s_auth_sent;
static bool s_sub_sent;                /* subscribe_entities sent on this connection (atomic exchange) */
static bool s_sub_retry;               /* it did not fit the queue: the link task sends it again, discovery done (atomic) */
static volatile int s_sub_id;          /* id of this connection's subscribe_entities, for its answer in the log */
static int64_t s_authed_at;            /* model_now_ms() of auth_ok (atomic): the registry answer is waited for 15 s */
#define REGISTRY_WAIT_MS 15000
/* round trip panel -> HA -> panel, measured with HA's ping every 10 s (console: hub) */
static struct {
    int count, slow, lost, last, max, sum, in_row;
    int64_t pending_at;
} s_rtt;
static volatile int64_t s_heard;      /* model_now_ms() of HA's last message */
static volatile int64_t s_stopped_at; /* the client's task ended by itself (WEBSOCKET_EVENT_FINISH) */
static volatile bool s_stopping;      /* restart_client() is stopping it */
static volatile bool s_test_deaf;     /* hub_ha_test("ha_deaf") */
static SemaphoreHandle_t s_restart_lock;
/* for the status over Wi-Fi (GET /status, services/diag.c): when the link last changed and why it is down */
static struct {
    int64_t since;
    int connects, losses, errors;
    char error[64];
} s_link;
static portMUX_TYPE s_link_lock = portMUX_INITIALIZER_UNLOCKED;

static void *json_alloc(size_t n)
{
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
}
/* nothing is sent while the socket is closed: the client would log an error for every message */
static void ws_send(cJSON *msg)
{
    char *txt = esp_websocket_client_is_connected(s_ws) ? cJSON_PrintUnformatted(msg) : NULL;
    if (txt) {
        esp_websocket_client_send_text(s_ws, txt, (int)strlen(txt), pdMS_TO_TICKS(2000));
        cJSON_free(txt);
    }
    cJSON_Delete(msg);
}
static int next_id(void)
{
    return __atomic_fetch_add(&s_next_id, 1, __ATOMIC_RELAXED);
}
/* After the entity registry answered (or did not, within REGISTRY_WAIT_MS): discovery, then the subscription with
   the machine's entities. Once per connection, from whichever task gets there first. */
static void subscribe(const cJSON *registry)
{
    if (__atomic_exchange_n(&s_sub_sent, true, __ATOMIC_ACQ_REL)) {
        return;
    }
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "subscribe_entities");
    model_lock();
    if (!__atomic_exchange_n(&s_sub_retry, false, __ATOMIC_ACQ_REL)) {
        coffee_on_result(K_REGISTRY, registry); /* a retry keeps what the registry answer found */
    }
    cJSON_AddItemToObject(m, "entity_ids", coffee_entity_list());
    model_unlock();
    /* through the link's queue like every message with an id: HA refuses an id lower than one it has seen */
    out_t o = {.msg = m, .kind = K_SUBSCRIBE, .link = s_link_gen};
    if (xQueueSend(s_queue, &o, 0) != pdTRUE) {
        /* never sent from here (ids would cross the link task's): the link task tries again within a second */
        ESP_LOGW(TAG, "call queue full: subscribing in a moment");
        cJSON_Delete(m);
        __atomic_store_n(&s_authed_at, model_now_ms() - REGISTRY_WAIT_MS - 1, __ATOMIC_RELAXED);
        __atomic_store_n(&s_sub_retry, true, __ATOMIC_RELEASE);
        __atomic_store_n(&s_sub_sent, false, __ATOMIC_RELEASE);
        return;
    }
    model_lock();
    if (s_authed && o.link == s_link_gen) { /* not on a connection lost meanwhile */
        coffee_on_link(true);
    }
    model_unlock();
}
/* answer to a call: hub_ha_call's kind back to coffee_parse.c; refused calls give NULL */
static void handle_result(const cJSON *msg)
{
    int id = cJSON_GetObjectItem(msg, "id")->valueint;
    bool ok = cJSON_IsTrue(cJSON_GetObjectItem(msg, "success"));
    if (id == s_sub_id) {
        ESP_LOGI(TAG, "subscription (id %d) %s", id, ok ? "accepted" : "refused");
    }
    const cJSON *result = cJSON_GetObjectItem(msg, "result");
    if (!ok) {
        const cJSON *err = cJSON_GetObjectItem(cJSON_GetObjectItem(msg, "error"), "message");
        ESP_LOGW(TAG, "call %d failed: %s", id, cJSON_IsString(err) ? err->valuestring : "?");
    }
    for (size_t i = 0; i < sizeof(s_calls) / sizeof(s_calls[0]); i++) {
        call_t *c = &s_calls[i];
        if (c->id != id) {
            continue;
        }
        ESP_LOGD(TAG, "call %d (kind %d) %s after %d ms", id, c->kind, ok ? "accepted" : "refused", (int)(model_now_ms() - c->sent));
        /* a successful call without a result still gets a value, so NULL always means refused */
        static cJSON none = {.type = cJSON_NULL};
        if (c->kind == K_REGISTRY) {
            c->id = 0;
            subscribe(ok ? result : NULL);
            return;
        }
        model_lock();
        coffee_on_result(c->kind, ok ? (result ? result : &none) : NULL);
        model_unlock();
        c->id = 0;
        return;
    }
}
/*
 * Sent as soon as the socket opens. esp_websocket_client 1.5 can leave HA's first frame (auth_required) in its
 * buffer until the next 10 s read timeout, and by then HA has stopped waiting for the token (seen on the board).
 */
static void send_auth(void)
{
    if (s_auth_sent) {
        return;
    }
    s_auth_sent = true;
    cJSON *a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "type", "auth");
    cJSON_AddStringToObject(a, "access_token", s_token);
    ws_send(a);
}
/* one line on why the connection is down; logged when it changes, so a long outage does not fill the log */
static void link_note(const char *text, bool failed)
{
    taskENTER_CRITICAL(&s_link_lock);
    bool changed = strcmp(text, s_link.error) != 0;
    s_link.errors += failed;
    strlcpy(s_link.error, text, sizeof(s_link.error));
    taskEXIT_CRITICAL(&s_link_lock);
    if (changed) {
        ESP_LOGW(TAG, "%s%s", failed ? "cannot reach Home Assistant: " : "", text);
    }
}
static void handle_message(const char *txt)
{
    cJSON *msg = cJSON_Parse(txt);
    if (!msg) {
        ESP_LOGW(TAG, "bad JSON (%u bytes)", (unsigned)strlen(txt));
        return;
    }
    s_heard = model_now_ms();
    const cJSON *type = cJSON_GetObjectItem(msg, "type");
    const char *t = cJSON_IsString(type) ? type->valuestring : "";
    if (!strcmp(t, "auth_required")) {
        send_auth();
    } else if (!strcmp(t, "auth_ok")) {
        ESP_LOGI(TAG, "authenticated");
        s_rtt.pending_at = 0;
        s_rtt.in_row = 0;
        s_link_gen++; /* before s_authed: a call accepted from now on belongs to this connection */
        s_authed = true;
        taskENTER_CRITICAL(&s_link_lock);
        s_link.since = model_now_ms();
        s_link.connects++;
        s_link.error[0] = 0;
        taskEXIT_CRITICAL(&s_link_lock);
        /* the entity registry first (which entities are the machine's), then the subscription (subscribe) */
        __atomic_store_n(&s_authed_at, model_now_ms(), __ATOMIC_RELAXED);
        __atomic_store_n(&s_sub_retry, false, __ATOMIC_RELEASE);
        __atomic_store_n(&s_sub_sent, false, __ATOMIC_RELEASE);
        model_lock();
        cJSON *reg = ha_disc_request();
        model_unlock();
        if (hub_ha_call(reg, K_REGISTRY) < 0) {
            subscribe(NULL);
        }
    } else if (!strcmp(t, "auth_invalid")) {
        ESP_LOGE(TAG, "the access token was rejected");
        link_note("the access token was rejected", true);
    } else if (!strcmp(t, "event")) {
        model_lock();
        coffee_on_event(cJSON_GetObjectItem(msg, "event"));
        model_unlock();
    } else if (!strcmp(t, "result")) {
        handle_result(msg);
    } else if (!strcmp(t, "pong") && s_test_deaf) {
        /* test: as if HA had not answered */
    } else if (!strcmp(t, "pong")) {
        if (s_rtt.in_row) {
            ESP_LOGI(TAG, "HA answers pings again, %d missed", s_rtt.in_row);
            s_rtt.in_row = 0;
        }
        if (s_rtt.pending_at) {
            int ms = (int)(model_now_ms() - s_rtt.pending_at);
            s_rtt.pending_at = 0;
            s_rtt.count++;
            s_rtt.sum += ms;
            s_rtt.last = ms;
            s_rtt.max = ms > s_rtt.max ? ms : s_rtt.max;
            if (ms > PING_SLOW_MS) {
                s_rtt.slow++;
                ESP_LOGW(TAG, "slow round trip to HA: %d ms", ms);
            }
        }
    }
    cJSON_Delete(msg);
}
static void link_error(const esp_websocket_error_codes_t *e)
{
    char text[64];
    switch (e->error_type) {
    case WEBSOCKET_ERROR_TYPE_TCP_TRANSPORT:
        snprintf(text, sizeof(text), "no connection (errno %d, %s)", e->esp_transport_sock_errno, esp_err_to_name(e->esp_tls_last_esp_err));
        break;
    case WEBSOCKET_ERROR_TYPE_PONG_TIMEOUT:
        snprintf(text, sizeof(text), "no answer to pings for 30 s");
        break;
    case WEBSOCKET_ERROR_TYPE_HANDSHAKE:
        snprintf(text, sizeof(text), "handshake refused (HTTP %d)", e->esp_ws_handshake_status_code);
        break;
    case WEBSOCKET_ERROR_TYPE_SERVER_CLOSE:
        snprintf(text, sizeof(text), "closed by Home Assistant");
        break;
    default:
        snprintf(text, sizeof(text), "error %d", (int)e->error_type);
        break;
    }
    link_note(text, true);
}
static void link_down(void)
{
    bool was = s_authed;
    if (was) {
        taskENTER_CRITICAL(&s_link_lock);
        s_link.since = model_now_ms();
        s_link.losses++;
        taskEXIT_CRITICAL(&s_link_lock);
    }
    s_auth_sent = false;
    s_authed = false;
    if (was) {
        ESP_LOGW(TAG, "connection lost");
        model_lock();
        coffee_on_link(false);
        model_unlock();
    }
}
static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const esp_websocket_event_data_t *d = data;
    if (id == WEBSOCKET_EVENT_CONNECTED) {
        send_auth();
    } else if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_ERROR) {
        if (id == WEBSOCKET_EVENT_ERROR) {
            link_error(&d->error_handle);
        }
        link_down();
    } else if (id == WEBSOCKET_EVENT_CLOSED) {
        /* HA closed the socket (it restarts): no DISCONNECTED event comes for this. Before 2026-11-08 the panel went
           on believing it was connected and the client never tried again (enable_close_reconnect was off). */
        link_note("closed by Home Assistant", false);
        link_down();
    } else if (id == WEBSOCKET_EVENT_FINISH) {
        if (!s_stopping) {
            ESP_LOGW(TAG, "the connection stopped by itself");
            s_stopped_at = model_now_ms();
        }
        link_down();
    } else if (id == WEBSOCKET_EVENT_DATA && d->op_code == 1 && d->data_ptr) {
        if (d->payload_offset + d->data_len + 1 > RX_MAX) {
            ESP_LOGW(TAG, "message too long: %d", d->payload_len);
            return;
        }
        memcpy(s_rx + d->payload_offset, d->data_ptr, (size_t)d->data_len);
        if (d->payload_offset + d->data_len >= d->payload_len) {
            s_rx[d->payload_len] = 0;
            handle_message(s_rx);
        }
    }
}
/* stop and start the client; from any task but the client's own */
static void restart_client(const char *why)
{
    xSemaphoreTake(s_restart_lock, portMAX_DELAY);
    ESP_LOGW(TAG, "new connection: %s", why);
    s_stopping = true;
    esp_websocket_client_stop(s_ws); /* "Client was not started" when its task had already ended */
    s_stopping = false;
    s_stopped_at = 0;
    s_test_deaf = false;
    link_down();
    esp_websocket_client_start(s_ws);
    xSemaphoreGive(s_restart_lock);
}
/* sends one message from hub_ha_call, unless the connection it was made on has gone since */
static void send_out(out_t *o)
{
    if (!s_authed || o->link != s_link_gen) {
        ESP_LOGW(TAG, "call (kind %d) dropped: the connection to HA was lost", o->kind);
        cJSON_Delete(o->msg);
        return;
    }
    /* the id is given here, in the one task that sends ids, so they reach HA in increasing order */
    o->id = next_id();
    cJSON_DeleteItemFromObject(o->msg, "id");
    cJSON_AddNumberToObject(o->msg, "id", o->id);
    if (o->kind == K_SUBSCRIBE || o->kind == K_REGISTRY) {
        ESP_LOGI(TAG, "%s sent, id %d", o->kind == K_SUBSCRIBE ? "subscription" : "entity registry request", o->id);
    }
    if (o->kind == K_SUBSCRIBE) {
        s_sub_id = o->id;
    } else {
        s_calls[s_call_pos] = (call_t){o->id, o->kind, model_now_ms()};
        s_call_pos = (s_call_pos + 1) % (int)(sizeof(s_calls) / sizeof(s_calls[0]));
    }
    ws_send(o->msg);
}
static void task(void *arg)
{
    int64_t next_ping = 0, next_second = 0;
    for (;;) {
        out_t o;
        bool got = xQueueReceive(s_queue, &o, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (got) {
            send_out(&o);
        }
        int64_t now = model_now_ms();
        if (now >= next_second) { /* a drink in flight, the local store's minute; here, not in the timer task */
            next_second = now + 1000;
            coffee_on_second();
        }
        if (s_authed && !__atomic_load_n(&s_sub_sent, __ATOMIC_ACQUIRE) && now - __atomic_load_n(&s_authed_at, __ATOMIC_RELAXED) > REGISTRY_WAIT_MS) {
            if (__atomic_load_n(&s_sub_retry, __ATOMIC_ACQUIRE)) {
                ESP_LOGI(TAG, "subscribing again (the call queue was full)");
            } else {
                ESP_LOGW(TAG, "no answer from the entity registry: subscribing with the default names");
            }
            subscribe(NULL);
        }
        if (got) {
            continue;
        }
        if (s_stopped_at && now - s_stopped_at > 5000) {
            restart_client("the last one had stopped");
            continue;
        }
        if (s_authed && now > next_ping) {
            if (s_rtt.pending_at) {
                s_rtt.lost++;
                if (++s_rtt.in_row == 1) {
                    ESP_LOGW(TAG, "HA did not answer a ping for %d ms", (int)(now - s_rtt.pending_at));
                }
                if (s_rtt.in_row >= PING_MISSES) {
                    s_rtt.pending_at = 0;
                    s_rtt.in_row = 0;
                    restart_client("HA did not answer " STR(PING_MISSES) " pings in a row");
                    continue;
                }
            }
            s_rtt.pending_at = now;
            cJSON *m = cJSON_CreateObject();
            cJSON_AddNumberToObject(m, "id", next_id());
            cJSON_AddStringToObject(m, "type", "ping");
            ws_send(m);
            next_ping = now + PING_MS;
        } else if (!s_authed) {
            s_rtt.pending_at = 0;
        }
    }
}
int hub_ha_call(cJSON *msg, int kind)
{
    if (!msg) {
        return -1;
    }
    if (!s_queue || !s_authed) {
        ESP_LOGW(TAG, "call while not connected to HA (kind %d): not sent", kind);
        cJSON_Delete(msg);
        return -1;
    }
    out_t o = {.msg = msg, .id = 0, .kind = kind, .link = s_link_gen}; /* the id comes in send_out */
    if (xQueueSend(s_queue, &o, 0) != pdTRUE) {
        ESP_LOGW(TAG, "call queue full (kind %d): not sent", kind);
        cJSON_Delete(msg);
        return -1;
    }
    return 0;
}
void hub_ha_stats(void)
{
    printf("HA %s, round trip last %d ms, avg %d, max %d, %d pings, %d over %d ms, %d unanswered\n", s_authed ? "connected" : "not connected",
           s_rtt.last, s_rtt.count ? s_rtt.sum / s_rtt.count : 0, s_rtt.max, s_rtt.count, s_rtt.slow, PING_SLOW_MS, s_rtt.lost);
}
void hub_ha_status(hub_ha_status_t *st)
{
    taskENTER_CRITICAL(&s_link_lock);
    *st = (hub_ha_status_t){.connected = s_authed, .since_ms = s_link.since, .heard_ms = s_heard, .connects = s_link.connects,
                            .losses = s_link.losses, .errors = s_link.errors, .rtt_last = s_rtt.last,
                            .rtt_avg = s_rtt.count ? s_rtt.sum / s_rtt.count : 0, .pings_lost = s_rtt.lost, .pings_in_row = s_rtt.in_row};
    strlcpy(st->error, s_link.error, sizeof(st->error));
    taskEXIT_CRITICAL(&s_link_lock);
}

/* the client starts once Wi-Fi has an address: started earlier, its first try fails and waits out the 5 s reconnect */
static volatile bool s_net_up;
static void maybe_start(void)
{
    /* called from the main task (hub_ha_start) and the event task (net.c), whichever comes last starts it */
    static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
    static bool started;
    taskENTER_CRITICAL(&lock);
    bool go = s_ws && s_net_up && !started;
    started |= go;
    taskEXIT_CRITICAL(&lock);
    if (go) {
        esp_websocket_client_start(s_ws);
        ESP_LOGI(TAG, "connecting");
    }
}
void hub_ha_start(const char *url, const char *token)
{
    static char uri[160];
    size_t n = strlen(url);
    while (n && url[n - 1] == '/') {
        n--;
    }
    bool tls = strncmp(url, "https", 5) == 0;
    const char *rest = tls ? url + 5 : strncmp(url, "http", 4) == 0 ? url + 4 : url;
    snprintf(uri, sizeof(uri), "%s%.*s/api/websocket", tls ? "wss" : "ws", (int)(url + n - rest), rest);
    s_token = strdup(token);
    cJSON_Hooks hooks = {json_alloc, free};
    cJSON_InitHooks(&hooks);
    s_rx = heap_caps_malloc(RX_MAX, MALLOC_CAP_SPIRAM);
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(out_t));
    s_restart_lock = xSemaphoreCreateMutex();
    const esp_websocket_client_config_t cfg = {
        .uri = uri,
        .buffer_size = 4096,
        .task_stack = 8192,
        .reconnect_timeout_ms = 5000,
        .network_timeout_ms = 10000,
        .ping_interval_sec = 10,
        /* a dead connection (HA restart, Wi-Fi drop without a FIN) is noticed in 30 s, not the default 120 s */
        .pingpong_timeout_sec = 30,
        /* when HA closes the socket (restart, update) try again like after any other loss; off, the client's task
           ends and nothing reconnects (seen 2026-11-08: HA restarted at 05:15, the panel stayed offline) */
        .enable_close_reconnect = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    s_ws = esp_websocket_client_init(&cfg);
    esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_event, NULL);
    xTaskCreate(task, "hub_ha", 6144, NULL, 4, NULL);
    maybe_start();
}
/* diag.c, when HA has been unreachable for a while: a fresh client in case this one is stuck */
void hub_ha_reconnect(void)
{
    if (!s_ws || !s_net_up) {
        return;
    }
    restart_client("self-repair");
}
bool hub_ha_test(const char *what)
{
    if (!s_authed) {
        return false;
    }
    if (!strcmp(what, "ha_close")) {
        /* HA closes the connection of a client that sends something other than JSON, as it does when it restarts */
        ESP_LOGW(TAG, "test: sending HA a message it cannot read, it closes the connection");
        static const char bad[] = "not json";
        esp_websocket_client_send_text(s_ws, bad, sizeof(bad) - 1, pdMS_TO_TICKS(2000));
        return true;
    }
    if (!strcmp(what, "ha_deaf")) {
        ESP_LOGW(TAG, "test: ignoring HA's answers to pings until the next connection");
        s_test_deaf = true;
        return true;
    }
    return false;
}
void hub_ha_net_up(void)
{
    s_net_up = true;
    maybe_start();
}
