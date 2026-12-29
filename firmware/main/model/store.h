/* Local store: drink counts, 30-day and 12-month history and maintenance, kept in NVS (Task 2).
   Used when the backend has no history of its own (direct mode, or Home Assistant without the package). */
#pragma once
#include <stdint.h>
#include <time.h>
#include "coffee.h"

void store_init(void);                                                  /* loads from NVS into M */
/* Counting rule, design 7.4. Call on every status change; calling again with the same status (e.g. once a minute) is
   harmless and is what moves "today" past midnight on an idle machine. Writes NVS, so the caller's task stack must be in
   internal RAM. */
void store_on_status(const char *status, int64_t now_ms, time_t now);
void store_maint_done(mtask_t t, time_t now);
/* Factory reset: forgets the counts, the history and the maintenance dates, in RAM and in NVS (a restart follows). */
void store_erase(void);
