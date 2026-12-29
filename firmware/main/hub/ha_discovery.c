/* Home Assistant mode: which of HA's entities are the coffee machine's, and what the machine can do.
   1. The entity registry (config/entity_registry/list_for_display, allowed for a non-admin token) gives the machine's
      prefix: of the sensors "<prefix>_status" whose prefix also has a start button, the one with the most of the
      component's other entities next to it. A mapped status entity named <prefix>_status gives the prefix in any case;
      refused, too large or not answered, the prefix stays that one, the one found on an earlier connection, or the
      default ("coffee_machine"). Play/Pause may be named "select_play_pause" (roles_set_play_pause_alias).
   2. The subscription asks for every role's entity; the ones HA has are in its first snapshot, and only those count:
      rc_avail, can_power and can_stop follow them. A role mapped in settings (S.map) wins over the prefix.
   Every function runs with the model lock held. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "backend.h"
#include "hub.h"
#include "roles.h"
#include "settings.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define MAX_CAND 8  /* sensors named *_status considered for the machine */
#define MAX_LIST 48 /* the machine's entities kept for the web page's dropdowns */

typedef struct { char id[64]; char name[40]; } dent_t;
static dent_t *s_list; /* PSRAM on the device; NULL until the registry answered */
static int s_list_n;
static bool s_found[ER_COUNT];

static const char *str(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

static bool list_alloc(void)
{
    if (!s_list) {
#ifdef ESP_PLATFORM
        s_list = heap_caps_malloc(MAX_LIST * sizeof *s_list, MALLOC_CAP_SPIRAM);
#else
        s_list = malloc(MAX_LIST * sizeof *s_list);
#endif
    }
    s_list_n = 0;
    return s_list != NULL;
}

static bool machine_domain(const char *id)
{
    return !strncmp(id, "sensor.", 7) || !strncmp(id, "switch.", 7) || !strncmp(id, "button.", 7);
}

cJSON *ha_disc_request(void)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "config/entity_registry/list_for_display");
    return m;
}

static bool has_prefix(char set[][48], int n, const char *p)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(set[i], p)) return true;
    return false;
}

void ha_disc_registry(const cJSON *result)
{
    char p[48];
    /* a mapped status named <prefix>_status gives the prefix of the unmapped roles, with or without the registry */
    if (roles_mapped(ER_STATUS) && roles_prefix_of(ER_STATUS, S.map[ER_STATUS], p, sizeof p)) roles_set_prefix(p);
    const cJSON *ents = cJSON_GetObjectItemCaseSensitive(result, "entities");
    if (!cJSON_IsArray(ents)) {
        printf("ha: no entity registry (%s): the machine prefix stays \"%s\"\n", result ? "unexpected answer" : "refused",
               roles_prefix());
        return;
    }
    const cJSON *e;
    /* 1. the prefixes that have a start button (make_* / select_*): rare, so the machine is among the first few */
    char starts[MAX_CAND][48];
    int ns = 0;
    bool full = false;
    cJSON_ArrayForEach(e, ents) {
        const char *ei = str(e, "ei");
        for (int r = ER_START_0; ei && r < ER_COUNT; r++) {
            if (!roles_prefix_of((erole_t)r, ei, p, sizeof p) || has_prefix(starts, ns, p)) continue;
            if (ns < MAX_CAND) strcpy(starts[ns++], p);
            else full = true;
        }
    }
    if (full) printf("ha: more than %d devices with coffee start buttons: only the first %d are considered\n", MAX_CAND, MAX_CAND);
    /* 2. candidates: the mapped status entity, or every sensor <prefix>_status whose prefix has a start button */
    bool mapped = roles_mapped(ER_STATUS);
    char cand[MAX_CAND][48];
    int score[MAX_CAND] = {0}, nc = 0;
    const char *cand_di[MAX_CAND] = {0};
    bool cand_esphome[MAX_CAND] = {0};
    cJSON_ArrayForEach(e, ents) {
        const char *ei = str(e, "ei");
        if (!ei || nc >= MAX_CAND) continue;
        if (mapped) {
            if (strcmp(ei, S.map[ER_STATUS])) continue;
            if (!roles_prefix_of(ER_STATUS, ei, cand[nc], sizeof cand[nc])) cand[nc][0] = 0;
        } else if (!roles_prefix_of(ER_STATUS, ei, cand[nc], sizeof cand[nc]) || !has_prefix(starts, ns, cand[nc])) {
            continue;
        }
        cand_di[nc] = str(e, "di");
        const char *pl = str(e, "pl");
        cand_esphome[nc] = pl && !strcmp(pl, "esphome");
        nc++;
    }
    /* 3. score: how many of the component's other entities share the prefix */
    bool pp_default[MAX_CAND] = {0}, pp_alias[MAX_CAND] = {0};
    cJSON_ArrayForEach(e, ents) {
        const char *ei = str(e, "ei");
        if (!ei) continue;
        for (int r = ER_POWER; r < ER_COUNT; r++) {
            if (!roles_prefix_of((erole_t)r, ei, p, sizeof p)) continue;
            for (int c = 0; c < nc; c++) {
                if (strcmp(p, cand[c])) continue;
                score[c]++;
                if (r == ER_PLAY_PAUSE) {
                    if (strstr(ei, "_select_play_pause") || !strcmp(ei, "button.select_play_pause")) pp_alias[c] = true;
                    else pp_default[c] = true;
                }
            }
        }
    }
    int best = -1;
    for (int c = 0; c < nc; c++)
        if (best < 0 || score[c] > score[best] || (score[c] == score[best] && cand_esphome[c] && !cand_esphome[best]))
            best = c;
    if (best >= 0 && (cand[best][0] || !mapped)) roles_set_prefix(cand[best]);
    if (best >= 0) roles_set_play_pause_alias(pp_alias[best] && !pp_default[best]);
    printf("ha: %d entities in the registry, machine prefix \"%s\"%s%s\n", cJSON_GetArraySize(ents), roles_prefix(),
           best < 0 ? " (default, no machine found)" : "", roles_play_pause_alias() ? ", Play/Pause is select_play_pause" : "");

    /* the machine's entities for the web page: same device as the status sensor, else same prefix */
    if (!list_alloc()) return;
    const char *di = best >= 0 ? cand_di[best] : NULL;
    size_t pl = strlen(roles_prefix());
    cJSON_ArrayForEach(e, ents) {
        const char *ei = str(e, "ei");
        if (!ei || !machine_domain(ei) || s_list_n >= MAX_LIST || strlen(ei) >= sizeof s_list[0].id) continue;
        const char *edi = str(e, "di");
        const char *obj = strchr(ei, '.') + 1;
        bool mine = di ? edi && !strcmp(edi, di) : pl && !strncmp(obj, roles_prefix(), pl) && obj[pl] == '_';
        bool used = false;
        for (int r = 0; r < ER_COUNT; r++) used |= roles_mapped((erole_t)r) && !strcmp(S.map[r], ei);
        if (!mine && !used) continue;
        const char *name = str(e, "en");
        snprintf(s_list[s_list_n].id, sizeof s_list[0].id, "%s", ei);
        snprintf(s_list[s_list_n].name, sizeof s_list[0].name, "%s", name ? name : obj);
        s_list_n++;
    }
}

void ha_disc_snapshot(const cJSON *add, bool first)
{
    if (first) memset(s_found, 0, sizeof s_found);
    bool any = false;
    for (int r = 0; r < ER_COUNT; r++) {
        char id[96], alt[96];
        bool has = roles_entity_id((erole_t)r, id, sizeof id) && cJSON_GetObjectItemCaseSensitive(add, id);
        /* Play/Pause under its other name (select_play_pause or play_pause): use that one from now on */
        if (!has && roles_entity_id_alt((erole_t)r, alt, sizeof alt) && cJSON_GetObjectItemCaseSensitive(add, alt)) {
            roles_set_play_pause_alias(!roles_play_pause_alias());
            has = true;
        }
        if (has) {
            any |= !s_found[r];
            s_found[r] = true;
        }
    }
    if (!first && !any) return;
    /* a select button needs Play/Pause to start the drink (the same rule as direct mode) */
    for (int rc = 0; rc < RC_COUNT; rc++)
        M.rc_avail[rc] = s_found[ER_START_0 + rc] && (!roles_is_select((erole_t)(ER_START_0 + rc)) || s_found[ER_PLAY_PAUSE]);
    M.can_power = s_found[ER_POWER];
    M.can_stop = s_found[ER_PLAY_PAUSE];
    caps_apply_tiles(S.tiles);
    if (first) {
        int n = 0;
        for (int rc = 0; rc < RC_COUNT; rc++) n += M.rc_avail[rc];
        printf("ha: machine \"%s\": status %s, %d recipes, power %s, Play/Pause %s\n", roles_prefix(),
               s_found[ER_STATUS] ? "found" : "missing", n, M.can_power ? "yes" : "no",
               !M.can_stop ? "no" : roles_play_pause_alias() ? "select_play_pause" : "play_pause");
    }
}

static void add_ent(cJSON *arr, const char *id, const char *name)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddStringToObject(o, "name", name);
    char dom[16];
    snprintf(dom, sizeof dom, "%.*s", (int)(strchr(id, '.') ? strchr(id, '.') - id : 0), id);
    cJSON_AddStringToObject(o, "domain", dom);
    cJSON_AddItemToArray(arr, o);
}

size_t ha_disc_json(char *buf, size_t n)
{
    if (!buf || !n) return 0;
    buf[0] = 0;
    model_lock();
    cJSON *root = cJSON_CreateObject();
    cJSON *ents = cJSON_AddArrayToObject(root, "entities");
    if (s_list && s_list_n) {
        for (int i = 0; i < s_list_n; i++) add_ent(ents, s_list[i].id, s_list[i].name);
    } else { /* no registry: the role entities HA has */
        for (int r = 0; r < ER_COUNT; r++) {
            char id[96];
            if (s_found[r] && roles_entity_id((erole_t)r, id, sizeof id)) add_ent(ents, id, strchr(id, '.') + 1);
        }
    }
    cJSON *roles = cJSON_AddArrayToObject(root, "roles");
    for (int r = 0; r < ER_COUNT; r++) {
        char id[96];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "key", roles_default_object_id((erole_t)r));
        cJSON_AddStringToObject(o, "domain", roles_domain((erole_t)r));
        /* the entity the panel uses: found in HA or mapped; "" when HA has no such entity */
        bool use = roles_entity_id((erole_t)r, id, sizeof id) && (s_found[r] || roles_mapped((erole_t)r));
        cJSON_AddStringToObject(o, "current", use ? id : "");
        cJSON_AddItemToArray(roles, o);
    }
    model_unlock();
    bool ok = cJSON_PrintPreallocated(root, buf, (int)n, false);
    cJSON_Delete(root);
    if (!ok) buf[0] = 0;
    return ok ? strlen(buf) : 0;
}
