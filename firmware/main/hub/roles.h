/* What each of the machine's entities is for. The ESPHome component names its entities by object id; these roles
   are what the panel needs from them, whichever backend reaches the machine. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "coffee.h"

typedef enum { ER_STATUS, ER_POWER, ER_PLAY_PAUSE, ER_START_0 /* + recipe_t */ } erole_t;
#define ER_COUNT (ER_START_0 + RC_COUNT)

/* The component's default object id of a role: "status", "power", "play_pause", "make_espresso",
   "select_espresso_2x", ... ; NULL outside 0..ER_COUNT-1. */
const char *roles_default_object_id(erole_t r);
/* Whether an ESPHome object id is the component's default for a role. Play/Pause also answers to
   "select_play_pause", the name in the component's own examples. */
bool roles_match_object_id(erole_t r, const char *object_id);
/* The entity domain of a role: "sensor" (status), "switch" (power), "button" (the rest). */
const char *roles_domain(erole_t r);
/* The 2x roles are optional: the component has no 2x action, so they exist only when the user defines such buttons;
   unmapped, RC_ESPRESSO_2X / RC_COFFEE_2X are not in rc_avail and the UI hides them.
   A start role that only selects the drink on the machine: Play/Pause then starts it. Mapped, the mapped button's
   object id decides: "select_..." or "..._select_..." is a select. */
bool roles_is_select(erole_t r);
/* The rule both backends use: an object id "select_..." (direct mode, unprefixed) or "<prefix>_select_..." (Home
   Assistant) is a select button. Its drink is offered only when Play/Pause was found too. */
bool roles_id_is_select(const char *object_id);

/* Home Assistant entity ids. A role mapped in settings (S.map[role], an entity id: it has a dot) uses that id;
   otherwise <domain>.<prefix>_<default object id>, the prefix being the machine's device name ("coffee_machine" by
   default, or what discovery found). Call with the model lock held once discovery runs (it sets the prefix). */
void roles_set_prefix(const char *prefix);
const char *roles_prefix(void);
/* Writes the role's entity id to buf; false (buf "") for a role out of range or a buffer too small. */
bool roles_entity_id(erole_t r, char *buf, size_t n);
bool roles_mapped(erole_t r);  /* S.map[r] holds an entity id */
/* HA mode: the machine names Play/Pause "select_play_pause" (the component's examples). Set by discovery; then the
   unmapped Play/Pause entity is button.<prefix>_select_play_pause. */
void roles_set_play_pause_alias(bool on);
bool roles_play_pause_alias(void);
/* The other name of an unmapped Play/Pause (the one roles_entity_id does not give); false for every other role. */
bool roles_entity_id_alt(erole_t r, char *buf, size_t n);
/* Whether entity_id is <domain>.<prefix>_<default object id> of the role (or <domain>.<default object id>, prefix
   ""); writes the prefix. Play/Pause also matches "select_play_pause". */
bool roles_prefix_of(erole_t r, const char *entity_id, char *prefix, size_t n);
