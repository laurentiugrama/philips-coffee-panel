#pragma once
#include <stdbool.h>
#include "lvgl.h"
void console_start(lv_display_t *disp);
/* Console hooks, tried in this order for a command the console does not know; true = handled.
   ui_console: screens and modals (ui_core.c). mock_console: demo scenarios (hub/demo.c). */
bool ui_console(const char *cmd, const char *a, const char *b);
bool mock_console(const char *cmd, const char *a);
