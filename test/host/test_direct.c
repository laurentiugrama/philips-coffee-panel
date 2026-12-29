/* Direct mode end to end: direct.c (the client task's loop, BACKEND_DIRECT, the local store) against
 * tools/fake_esphome/server.py over a real socket.
 *
 *   test_direct PORT [KEY] [--without RECIPE_KEY]
 *   test_direct PORT --dead      nothing listens on PORT: the client retries with a growing backoff
 *   test_direct PORT --heat PID  the device starts Off and takes 4 s to heat (--start-off --transition-seconds 4):
 *                                the 2-minute heat timeout, then the device (PID) killed while a drink waits
 *
 * Makes drinks (make_ and select_ + Play/Pause), checks that the store counts them, that Stop works and a stopped drink
 * is not counted, power off and a drink from Off, a missing recipe hidden, the controls off, and a reconnect.
 * The model clock (stub_set_now_ms) runs with real time plus an offset, so an 11 s brew takes 1.5 s.
 * Run by tools/test_host.sh, which starts the fake device. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "backend.h"
#include "coffee.h"
#include "direct.h"
#include "settings.h"
#include "store.h"

void stub_set_now_ms(int64_t ms);

static int fails;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            fails++;                                                              \
        }                                                                         \
    } while (0)

/* the local store's NVS, in memory: store_init loads back what was counted */
static struct { char key[8]; unsigned char v[2048]; size_t n; } nvs[8];
bool store_nvs_get(const char *key, void *buf, size_t *n)
{
    for (int i = 0; i < 8; i++)
        if (!strcmp(nvs[i].key, key)) {
            if (*n < nvs[i].n) return false;
            memcpy(buf, nvs[i].v, nvs[i].n);
            *n = nvs[i].n;
            return true;
        }
    return false;
}
void store_nvs_set(const char *key, const void *buf, size_t n)
{
    for (int i = 0; i < 8 && n <= sizeof nvs[i].v; i++)
        if (!nvs[i].key[0] || !strcmp(nvs[i].key, key)) {
            snprintf(nvs[i].key, sizeof nvs[i].key, "%s", key);
            memcpy(nvs[i].v, buf, n);
            nvs[i].n = n;
            return;
        }
}
void store_nvs_commit(void) {}

static int64_t real_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t s_offset = 100000;
static void step(void)
{
    stub_set_now_ms(real_ms() + s_offset);
    direct_step(50);
    stub_set_now_ms(real_ms() + s_offset);
}

static bool wait_for(const char *status, int timeout_ms)
{
    int64_t until = real_ms() + timeout_ms;
    while (!(M.link_up && !strcmp(M.status, status))) {
        if (real_ms() > until) {
            fprintf(stderr, "timeout waiting for '%s' (have '%s', link %d)\n", status, M.status, M.link_up);
            fails++;
            return false;
        }
        step();
    }
    return true;
}

static void run_for(int ms)
{
    int64_t until = real_ms() + ms;
    while (real_ms() < until) step();
}

static bool send(cmd_type_t type, int arg) { return coffee_send(&(coffee_cmd_t){type, arg}); }

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s PORT [KEY] [--without RECIPE_KEY]\n", argv[0]);
        return 2;
    }
    const char *without = NULL, *key = NULL;
    bool dead = false;
    int heat_pid = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--without") && i + 1 < argc) without = argv[++i];
        else if (!strcmp(argv[i], "--dead")) dead = true;
        else if (!strcmp(argv[i], "--heat") && i + 1 < argc) heat_pid = atoi(argv[++i]);
        else key = argv[i];
    }
    model_init();
    settings_set_controls(true);
    memset(S.tiles, -1, sizeof S.tiles);
    snprintf(S.dev_host, sizeof S.dev_host, "127.0.0.1:%s", argv[1]);
    snprintf(S.dev_key, sizeof S.dev_key, "%s", key ? key : "");
    S.mode = 2;
    BACKEND_DIRECT.start();
    CHECK(backend_current() == &BACKEND_DIRECT);
    const char *mode = key ? "noise" : "plaintext";
    direct_status_t st;

    if (dead) { /* tries at 0, 1 s, 3 s: the backoff doubles from 1 s */
        run_for(3500);
        direct_status(&st);
        CHECK(!st.connected && st.connects == 0 && !M.link_up);
        CHECK(st.backoff_ms >= 4000 && st.backoff_ms <= 8000); /* tries at 0, 1 s, 3 s */
        CHECK(strstr(st.error, "connect failed") != NULL);
        CHECK(!send(CMD_DRINK, RC_ESPRESSO));
        CHECK(send(CMD_MAINT_DONE, MT_DESCALE)); /* local: works offline */
        step();
        CHECK(M.maint[MT_DESCALE].logged);
        printf("test_direct (dead device: %s, next try in %d s): %s\n", st.error, st.backoff_ms / 1000,
               fails ? "FAIL" : "ok");
        return fails ? 1 : 0;
    }

    printf("  [%s] connect, entities, Idle\n", mode);
    if (heat_pid) {
        printf("  [%s] drink from Off: no Idle in 2 minutes\n", mode);
        if (!wait_for("Off", 5000)) return 1;
        uint8_t n0 = M.alert_n;
        CHECK(send(CMD_DRINK, RC_ESPRESSO));
        wait_for("Preparing", 3000);
        CHECK(M.script_busy);
        s_offset += 121000;
        step();
        CHECK(!M.script_busy && M.alert_n == n0 + 1 && !strcmp(M.alert, "The machine did not get ready in 2 minutes."));
        printf("  [%s] drink from Off, the device gone while it heats\n", mode);
        wait_for("Idle", 6000);
        CHECK(send(CMD_POWER, 0));
        wait_for("Off", 10000);
        CHECK(send(CMD_DRINK, RC_COFFEE));
        wait_for("Preparing", 3000);
        CHECK(M.script_busy);
        kill(heat_pid, SIGTERM);
        int64_t until = real_ms() + 5000;
        while (M.link_up && real_ms() < until) step();
        CHECK(!M.link_up && !M.script_busy);
        CHECK(!strcmp(M.alert, "The connection was lost before the drink started."));
        printf("test_direct (%s, heat): %s\n", mode, fails ? "FAIL" : "ok");
        return fails ? 1 : 0;
    }
    if (!wait_for("Idle", 5000)) return 1;
    direct_status(&st);
    CHECK(st.connected && st.connects == 1 && !strcmp(st.device, "coffee-machine"));
    CHECK(M.can_power && M.can_stop);
    CHECK(M.rc_avail[RC_ESPRESSO] && M.rc_avail[RC_ESPRESSO_2X] && M.rc_avail[RC_HOT_WATER]);
    char buf[4096];
    CHECK(BACKEND_DIRECT.discovery_json(buf, sizeof buf) > 0 && strstr(buf, "\"current\":\"make_espresso\""));

    if (without) {
        printf("  [%s] --without %s: hidden, refused\n", mode, without);
        int rc = -1;
        for (int r = 0; r < RC_COUNT; r++)
            if (!strcmp(RECIPE_KEY[r], without)) rc = r;
        CHECK(rc >= 0 && !M.rc_avail[rc]);
        CHECK(!drink_avail(recipe_drink((recipe_t)rc)) || rc == RC_ESPRESSO_2X || rc == RC_COFFEE_2X);
        if (rc != RC_ESPRESSO_2X && rc != RC_COFFEE_2X)
            for (int i = 0; i < M.n_tiles; i++) CHECK(M.tiles[i] != (int)recipe_drink((recipe_t)rc));
        CHECK(!send(CMD_DRINK, rc));
        CHECK(!M.script_busy);
        int others = 0;
        for (int r = 0; r < RC_COUNT; r++) others += r != rc && M.rc_avail[r];
        CHECK(others == RC_COUNT - 1);
        direct_reset();
        printf("test_direct (%s, without %s): %s\n", mode, without, fails ? "FAIL" : "ok");
        return fails ? 1 : 0;
    }

    printf("  [%s] espresso: busy, Brewing, 11 s, Idle, counted\n", mode);
    int esp0 = M.total[DR_ESPRESSO], today0 = M.today[DR_ESPRESSO];
    CHECK(send(CMD_DRINK, RC_ESPRESSO));
    CHECK(M.script_busy);
    CHECK(!send(CMD_DRINK, RC_COFFEE)); /* one at a time */
    wait_for("Brewing Espresso", 3000);
    CHECK(M.script_busy);
    s_offset += 11000;
    wait_for("Idle", 5000);
    step();
    CHECK(!M.script_busy);
    CHECK(M.total[DR_ESPRESSO] == esp0 + 1);
    CHECK(M.today[DR_ESPRESSO] == today0 + 1);

    printf("  [%s] coffee, Stop after 1 s: Idle, not counted\n", mode);
    int cof0 = M.total[DR_COFFEE];
    CHECK(!send(CMD_STOP, 0)); /* not brewing */
    CHECK(send(CMD_DRINK, RC_COFFEE));
    wait_for("Brewing Coffee", 3000);
    run_for(300);
    int64_t t0 = real_ms();
    CHECK(send(CMD_STOP, 0));
    wait_for("Idle", 3000);
    CHECK(real_ms() - t0 < 1000); /* stopped, not finished */
    step();
    CHECK(!M.script_busy);
    CHECK(M.total[DR_COFFEE] == cof0);

    printf("  [%s] 2x espresso: select, '2x Espresso selected', Play/Pause, Brewing, counted 2\n", mode);
    esp0 = M.total[DR_ESPRESSO];
    CHECK(send(CMD_DRINK, RC_ESPRESSO_2X));
    wait_for("2x Espresso selected", 3000);
    wait_for("Brewing 2x Espresso", 3000);
    s_offset += 11000;
    wait_for("Idle", 5000);
    step();
    CHECK(!M.script_busy);
    CHECK(M.total[DR_ESPRESSO] == esp0 + 2);

    printf("  [%s] power off: Cleaning, Off; espresso from Off: Preparing, Idle, Brewing, counted\n", mode);
    CHECK(send(CMD_POWER, 0));
    wait_for("Off", 4000);
    esp0 = M.total[DR_ESPRESSO];
    CHECK(send(CMD_DRINK, RC_ESPRESSO));
    CHECK(M.script_busy);
    wait_for("Preparing", 3000);
    CHECK(M.script_busy);
    wait_for("Brewing Espresso", 4000);
    s_offset += 11000;
    wait_for("Idle", 5000);
    step();
    CHECK(!M.script_busy);
    CHECK(M.total[DR_ESPRESSO] == esp0 + 1);

    printf("  [%s] power: only the confirmed target; controls off while a drink heats: not started\n", mode);
    CHECK(!send(CMD_POWER, 1)); /* "Turn on" confirmed, the machine is already on */
    CHECK(send(CMD_POWER, 0));
    wait_for("Off", 4000);
    CHECK(!send(CMD_POWER, 0)); /* "Turn off" confirmed, it is already off */
    esp0 = M.total[DR_ESPRESSO];
    uint8_t n0 = M.alert_n;
    CHECK(send(CMD_DRINK, RC_ESPRESSO));
    wait_for("Preparing", 3000);
    CHECK(M.script_busy);
    settings_set_controls(false);
    step();
    CHECK(!M.script_busy && M.alert_n == n0 + 1 && strstr(M.alert, "controls were turned off"));
    settings_set_controls(true);
    wait_for("Idle", 4000);
    run_for(600);
    CHECK(!strcmp(M.status, "Idle") && M.total[DR_ESPRESSO] == esp0); /* nothing pressed after the heat */

    printf("  [%s] controls off: nothing sent\n", mode);
    settings_set_controls(false);
    CHECK(!send(CMD_DRINK, RC_ESPRESSO));
    CHECK(!send(CMD_POWER, 0));
    run_for(1200);
    CHECK(!strcmp(M.status, "Idle"));
    settings_set_controls(true);

    printf("  [%s] maintenance done goes to the store\n", mode);
    CHECK(send(CMD_MAINT_DONE, MT_GREASE));
    step();
    CHECK(M.maint[MT_GREASE].logged);

    printf("  [%s] demo mode: a drink made at the machine is still counted\n", mode);
    esp0 = M.total[DR_ESPRESSO];
    CHECK(send(CMD_DRINK, RC_ESPRESSO));
    wait_for("Brewing Espresso", 3000);
    model_set_demo(true);
    s_offset += 11000;
    run_for(3500); /* the brew ends at the machine; M shows the demo, not the device */
    CHECK(!strcmp(M.status, "Brewing Espresso"));
    CHECK(M.total[DR_ESPRESSO] == esp0); /* the store leaves M to the demo */
    model_set_demo(false);
    store_init(); /* as after a restart: the counts come back from NVS */
    CHECK(M.total[DR_ESPRESSO] == esp0 + 1);

    printf("  [%s] reconnect after the link drops\n", mode);
    direct_reset(); /* as a lost link: the next step connects again */
    CHECK(!M.link_up);
    wait_for("Idle", 5000);
    direct_status(&st);
    CHECK(st.connected);

    /* Manual mappings that make the device answer differently from what was confirmed: coffee's start is Play/Pause
       (nothing brews: the start stays pressed) and 2x espresso's start selects 2x coffee. */
    printf("  [%s] power off while the start is pressed: free at once\n", mode);
    snprintf(S.map[ER_START_0 + RC_COFFEE], sizeof S.map[0], "play_pause");
    snprintf(S.map[ER_START_0 + RC_ESPRESSO_2X], sizeof S.map[0], "select_coffee_2x");
    direct_reset();
    wait_for("Idle", 5000);
    CHECK(send(CMD_DRINK, RC_COFFEE));
    run_for(600);
    CHECK(M.script_busy && !strcmp(M.status, "Idle"));
    CHECK(send(CMD_POWER, 0));
    step();
    CHECK(!M.script_busy);
    wait_for("Off", 4000);
    CHECK(send(CMD_POWER, 1));
    wait_for("Idle", 4000);

    printf("  [%s] another drink shows as selected: Play/Pause not pressed\n", mode);
    n0 = M.alert_n;
    CHECK(send(CMD_DRINK, RC_ESPRESSO_2X));
    wait_for("2x Coffee selected", 3000);
    step();
    CHECK(!M.script_busy && M.alert_n == n0 + 1 && !strcmp(M.alert, "Another drink was selected at the machine."));
    run_for(600);
    CHECK(!strcmp(M.status, "2x Coffee selected")); /* not started */
    S.map[ER_START_0 + RC_COFFEE][0] = S.map[ER_START_0 + RC_ESPRESSO_2X][0] = 0;
    direct_reset();

    printf("test_direct (%s): %s\n", mode, fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
