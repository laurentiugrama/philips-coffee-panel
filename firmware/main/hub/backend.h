/* The machine backend: how commands reach the machine and where counts and history come from.
   "ha": through Home Assistant (hub_coffee.c); "direct": the ESPHome native API; "demo": simulated (demo.c). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "coffee.h"

typedef struct {
    const char *name;                       /* "ha", "direct", "demo" */
    void (*start)(void);
    bool (*send)(const coffee_cmd_t *c);    /* false: not sent */
    bool (*has_history)(void);              /* HA package present: counts/charts from HA; else local store */
    /* JSON of what discovery found, for the web settings dropdowns; NULL when the backend discovers nothing.
       {"entities":[{"id":"button.x_make_espresso","name":"Make Espresso","domain":"button"}],
        "roles":[{"key":"status","domain":"sensor","current":"sensor.x_status"}]}
       ids are entity ids in HA mode and object ids in direct mode; role key = roles_default_object_id(role). Returns length. */
    size_t (*discovery_json)(char *buf, size_t n);
} backend_t;
void backend_select(const backend_t *b);    /* sets the model sender */
const backend_t *backend_current(void);     /* NULL before the first backend_select */
extern const backend_t BACKEND_HA, BACKEND_DIRECT, BACKEND_DEMO;
