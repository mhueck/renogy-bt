/*
 * Boot diagnostics: the reason of the last reset and persistent reset counters in NVS.
 */
#pragma once

#include "vb_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize NVS, read the reset reason, and increment the persistent counters.
 * Call this function first in app_main. It does not stop the boot if NVS is defective.
 */
void vb_diag_init(void);

/** Returns the vb_reset_code_t of the last reset. */
vb_reset_code_t vb_diag_reset_code(void);

/** Returns a short name for a vb_reset_code_t value. */
const char *vb_diag_reset_name(uint8_t code);

/** Fill the reset code, the uptime and the counters of `st`. The caller sets the other fields. */
void vb_diag_fill_status(vb_status_t *st);

#ifdef __cplusplus
}
#endif
