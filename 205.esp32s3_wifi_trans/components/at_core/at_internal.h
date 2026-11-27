/* Internals shared between at_core.c and at_out.c. Not a public header. */
#pragma once

#include "at_core.h"

/* Creates the TX mutex, the URC queue and the URC task.  Safe to call once,
 * after at_core_bind_tx(). */
void at_out_init(void);
