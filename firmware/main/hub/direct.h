/* Direct mode (BACKEND_DIRECT): the panel talks to the coffee machine's ESPHome device over the native API
   (esphome_api.c), without Home Assistant. Counts, history and maintenance come from the local store (store.h).

   One client task owns the connection: it connects to S.dev_host (port 6053, or "host:port"), plaintext or with
   S.dev_key, maps the device's entities to roles (S.map wins, else the component's default object ids), feeds the
   status into the model and the store, and runs the commands the UI queues through BACKEND_DIRECT.send.
   Reconnects with a backoff of 1 s doubling to 60 s.

   The protocol-to-model glue below is portable: the host tests (test_direct_map, test_direct) drive it without
   FreeRTOS, over a real socket against tools/fake_esphome/server.py. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esphome_api.h"
#include "roles.h"

/* One turn of the client task: connects when due, waits up to timeout_ms for the device, runs the queued commands
   and the drink sequencer's timeouts. The device task calls it in a loop; host tests call it directly. */
void direct_step(int timeout_ms);
/* Tests only (not thread-safe: call it from the task that runs direct_step): forgets the session and the entity map,
   closes the socket; the next direct_step connects at once. */
void direct_reset(void);
/* Any task (diag.c's self-repair): the client task drops the session and connects again at once. */
void direct_reconnect(void);

typedef struct {
    bool connected;      /* subscribed to the device's states */
    int64_t since_ms;    /* model_now_ms() of the last connect or loss, 0 = not connected since boot */
    int64_t heard_ms;    /* model_now_ms() of the device's last message, 0 = none since boot */
    int connects, losses;
    int backoff_ms;      /* the wait before the next attempt */
    int entities;        /* entities the device listed */
    char error[48];      /* why the last attempt or session ended, "" if none */
    char device[ESPH_ID_MAX]; /* the device's name from its hello */
} direct_status_t;
void direct_status(direct_status_t *st);

/* ---- entity mapping (the client's callbacks call these; exposed for test_direct_map) ---- */
void direct_map_reset(void);
void direct_map_entity(esph_kind_t kind, const esph_entity_t *e);
/* Capabilities from the entities found: rc_avail, can_power, can_stop, tiles. Takes the model lock. */
void direct_map_done(void);
/* The device key of a role, 0 if the device has no such entity. */
uint32_t direct_role_key(erole_t r);

/* mDNS browse of _esphomelib._tcp, for the setup portal and the web settings dropdown:
   [{"name":"coffee-machine","host":"coffee-machine.local","ip":"192.0.2.5","port":6053}]. Blocks up to timeout_ms.
   Returns the length ("[]", 2, when nothing was found), or 0 when the browse failed, the list did not fit, or on the
   host. */
size_t direct_browse_json(char *buf, size_t n, int timeout_ms);

/* Console: "direct" prints the link status; "direct <host[:port]> [key]" switches the panel to direct mode with that
   device and restarts; "direct ha" switches back to Home Assistant and restarts. Never prints the key. */
bool direct_console(const char *cmd, const char *a, const char *b);
