/* Machine entity roles and their default ESPHome object ids. */
#include <stdio.h>
#include <string.h>
#include "roles.h"
#include "settings.h"

/* "make_<recipe>" starts the drink at once; "select_<recipe>" picks it and Play/Pause starts it */
static const char *const START_ID[RC_COUNT] = {
    "make_espresso", "select_espresso_2x", "make_coffee", "select_coffee_2x",
    "make_americano", "make_cappuccino", "make_latte_macchiato", "make_hot_water",
};

static char s_prefix[48] = "coffee_machine";
static bool s_pp_alias; /* HA has <prefix>_select_play_pause and no <prefix>_play_pause */
#define PP_ALIAS "select_play_pause"

const char *roles_default_object_id(erole_t r)
{
    switch (r) {
    case ER_STATUS: return "status";
    case ER_POWER: return "power";
    case ER_PLAY_PAUSE: return "play_pause";
    default: break;
    }
    if ((int)r < ER_START_0 || (int)r >= ER_COUNT) return NULL;
    return START_ID[r - ER_START_0];
}

bool roles_match_object_id(erole_t r, const char *object_id)
{
    const char *id = roles_default_object_id(r);
    if (!id || !object_id) return false;
    return !strcmp(object_id, id) || (r == ER_PLAY_PAUSE && !strcmp(object_id, "select_play_pause"));
}

const char *roles_domain(erole_t r)
{
    return r == ER_STATUS ? "sensor" : r == ER_POWER ? "switch" : "button";
}

bool roles_id_is_select(const char *object_id)
{
    return object_id && (!strncmp(object_id, "select_", 7) || strstr(object_id, "_select_"));
}

bool roles_is_select(erole_t r)
{
    const char *id = (int)r >= ER_START_0 ? roles_default_object_id(r) : NULL;
    if (!id) return false;
    if (S.map[r][0]) { /* mapped: what the mapped button is called (an entity id or an object id) */
        const char *dot = strchr(S.map[r], '.');
        id = dot ? dot + 1 : S.map[r];
    }
    return roles_id_is_select(id);
}

void roles_set_prefix(const char *prefix) { snprintf(s_prefix, sizeof s_prefix, "%s", prefix ? prefix : ""); }
const char *roles_prefix(void) { return s_prefix; }

void roles_set_play_pause_alias(bool on) { s_pp_alias = on; }
bool roles_play_pause_alias(void) { return s_pp_alias; }

static bool make_id(erole_t r, const char *id, char *buf, size_t n);
bool roles_entity_id(erole_t r, char *buf, size_t n)
{
    return make_id(r, r == ER_PLAY_PAUSE && s_pp_alias ? PP_ALIAS : roles_default_object_id(r), buf, n);
}

bool roles_entity_id_alt(erole_t r, char *buf, size_t n)
{
    if (n) buf[0] = 0;
    if (r != ER_PLAY_PAUSE || roles_mapped(r)) return false;
    return make_id(r, s_pp_alias ? roles_default_object_id(r) : PP_ALIAS, buf, n);
}

static bool make_id(erole_t r, const char *id, char *buf, size_t n)
{
    if (!n) return false;
    buf[0] = 0;
    if (!id) return false;
    /* a mapped entity id ("domain.object_id") wins; a value without a dot is a direct-mode object id */
    const char *map = S.map[r];
    int k = map[0] && strchr(map, '.') ? snprintf(buf, n, "%s", map)
            : s_prefix[0]                ? snprintf(buf, n, "%s.%s_%s", roles_domain(r), s_prefix, id)
                                         : snprintf(buf, n, "%s.%s", roles_domain(r), id);
    if (k < 0 || (size_t)k >= n) { buf[0] = 0; return false; }
    return true;
}

bool roles_mapped(erole_t r)
{
    return (int)r >= 0 && (int)r < ER_COUNT && S.map[r][0] && strchr(S.map[r], '.');
}

static bool prefix_of(const char *id, const char *dom, const char *entity_id, char *prefix, size_t n);
bool roles_prefix_of(erole_t r, const char *entity_id, char *prefix, size_t n)
{
    const char *id = roles_default_object_id(r), *dom = roles_domain(r);
    if (!id || !entity_id || !n) return false;
    /* the alias first: "x_select_play_pause" also ends in "_play_pause" */
    if (r == ER_PLAY_PAUSE && prefix_of(PP_ALIAS, dom, entity_id, prefix, n)) return true;
    return prefix_of(id, dom, entity_id, prefix, n);
}

static bool prefix_of(const char *id, const char *dom, const char *entity_id, char *prefix, size_t n)
{
    size_t dl = strlen(dom), il = strlen(id);
    if (strncmp(entity_id, dom, dl) || entity_id[dl] != '.') return false;
    const char *obj = entity_id + dl + 1;
    size_t ol = strlen(obj);
    if (ol == il && !strcmp(obj, id)) { prefix[0] = 0; return true; }
    if (ol < il + 2 || obj[ol - il - 1] != '_' || strcmp(obj + ol - il, id)) return false;
    size_t pl = ol - il - 1;
    if (pl >= n) return false;
    memcpy(prefix, obj, pl);
    prefix[pl] = 0;
    return true;
}
