/* Coffee model state, lock, dirty flag, command sender. */
#include <stdio.h>
#include <string.h>
#include "coffee.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#endif

coffee_t M;
static uint32_t s_dirty;
static coffee_sender_t s_sender;
static bool s_demo;
#ifdef ESP_PLATFORM
static SemaphoreHandle_t s_mtx;
#endif

const char *const RECIPE_KEY[RC_COUNT]  = {"espresso", "espresso_2x", "coffee", "coffee_2x", "americano",
                                          "cappuccino", "latte_macchiato", "hot_water"};
const char *const RECIPE_NAME[RC_COUNT] = {"espresso", "2× espresso", "coffee", "2× coffee", "americano",
                                          "cappuccino", "latte macchiato", "hot water"};
const int RECIPE_CUPS[RC_COUNT]     = {1, 2, 1, 2, 1, 1, 1, 1};
const int RECIPE_USUAL_S[RC_COUNT]  = {40, 70, 60, 110, 80, 90, 100, 30};
const char *const DRINK_KEY[DR_COUNT] = {"espresso", "coffee", "americano", "cappuccino", "latte_macchiato", "hot_water"};

drink_t recipe_drink(recipe_t r)
{
    switch (r) {
    case RC_ESPRESSO: case RC_ESPRESSO_2X: return DR_ESPRESSO;
    case RC_COFFEE: case RC_COFFEE_2X: return DR_COFFEE;
    case RC_AMERICANO: return DR_AMERICANO;
    case RC_CAPPUCCINO: return DR_CAPPUCCINO;
    case RC_LATTE: return DR_LATTE;
    default: return DR_HOT_WATER;
    }
}

recipe_t drink_recipe(drink_t d, bool twice)
{
    static const recipe_t R1[DR_COUNT] = {RC_ESPRESSO, RC_COFFEE, RC_AMERICANO, RC_CAPPUCCINO, RC_LATTE, RC_HOT_WATER};
    if ((int)d < 0 || d >= DR_COUNT) return RC_NONE;
    if (!twice) return R1[d];
    return d == DR_ESPRESSO ? RC_ESPRESSO_2X : d == DR_COFFEE ? RC_COFFEE_2X : RC_NONE;
}

bool drink_avail(drink_t d)
{
    recipe_t r = drink_recipe(d, false);
    return r != RC_NONE && M.rc_avail[r];
}

void caps_default_tiles(void) { caps_apply_tiles(NULL); }

void caps_apply_tiles(const int8_t want[4])
{
    int n = 0;
    memset(M.tiles, -1, sizeof M.tiles);
    for (int i = 0; want && i < 4; i++) {
        int d = want[i];
        if (d < 0 || d >= DR_COUNT || !drink_avail((drink_t)d)) continue;
        bool dup = false;
        for (int j = 0; j < n; j++) dup |= M.tiles[j] == d;
        if (!dup) M.tiles[n++] = (int8_t)d;
    }
    if (n == 0) /* defaults: the first 4 available drinks */
        for (int d = 0; d < DR_COUNT && n < 4; d++)
            if (drink_avail((drink_t)d)) M.tiles[n++] = (int8_t)d;
    M.n_tiles = n;
}

void caps_set_all(int n_drinks)
{
    memset(M.rc_avail, 0, sizeof M.rc_avail);
    M.rc_avail[RC_ESPRESSO] = M.rc_avail[RC_COFFEE] = true;
    if (n_drinks >= 3) M.rc_avail[RC_HOT_WATER] = true;
    if (n_drinks >= 4) M.rc_avail[RC_CAPPUCCINO] = M.rc_avail[RC_ESPRESSO_2X] = M.rc_avail[RC_COFFEE_2X] = true;
    if (n_drinks >= 6) M.rc_avail[RC_AMERICANO] = M.rc_avail[RC_LATTE] = true;
    M.can_power = M.can_stop = true;
    caps_default_tiles();
}

void model_init(void)
{
    memset(&M, 0, sizeof M);
    caps_set_all(4); /* until the backend reports what the machine has */
    s_dirty = 1;
#ifdef ESP_PLATFORM
    if (!s_mtx) s_mtx = xSemaphoreCreateRecursiveMutex();
#endif
}

#ifdef ESP_PLATFORM
void model_lock(void) { if (s_mtx) xSemaphoreTakeRecursive(s_mtx, portMAX_DELAY); }
void model_unlock(void) { if (s_mtx) xSemaphoreGiveRecursive(s_mtx); }
int64_t model_now_ms(void) { return esp_timer_get_time() / 1000; }
#endif /* host: model_lock/unlock/now_ms live in test/host/stubs.c */

void model_dirty(void) { __atomic_store_n(&s_dirty, 1, __ATOMIC_RELEASE); }
bool model_take_dirty(void) { return __atomic_exchange_n(&s_dirty, 0, __ATOMIC_ACQ_REL) != 0; }

void model_alert(const char *msg)
{
    snprintf(M.alert, sizeof M.alert, "%s", msg ? msg : "");
    M.alert_n++;
    model_dirty();
}

void model_set_sender(coffee_sender_t s) { s_sender = s; }
bool model_demo(void) { return __atomic_load_n(&s_demo, __ATOMIC_ACQUIRE); }
void model_set_demo(bool on) { __atomic_store_n(&s_demo, on, __ATOMIC_RELEASE); }
bool coffee_send(const coffee_cmd_t *c) { return s_sender ? s_sender(c) : false; }
