/* The active machine backend. */
#include "backend.h"

static const backend_t *s_cur;

void backend_select(const backend_t *b)
{
    s_cur = b;
    model_set_sender(b ? b->send : NULL);
}

const backend_t *backend_current(void) { return s_cur; }
