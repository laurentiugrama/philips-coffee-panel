/* Host stand-ins for the device-only parts of model.c. */
#include "coffee.h"

static int64_t s_now_ms = 100000;

void model_lock(void) {}
void model_unlock(void) {}
int64_t model_now_ms(void) { return s_now_ms; }
void stub_set_now_ms(int64_t ms) { s_now_ms = ms; }
