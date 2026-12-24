/* The board's MQTT payloads, written to match contract/schemas.
 * Host tests write these for many states and CI checks each one against the
 * schema, so the firmware and the contract can't drift apart. */
#pragma once

#include <stddef.h>

#include "hv_ctrl.h"

/* Air readings; NAN for a reading the board doesn't have (sent as null).
 * co2_ppm is a real NDIR reading (SCD4x), not an estimate from VOCs. */
typedef struct {
    float temp_c, rh_pct, co2_ppm;
} hv_air_t;

/* Return the length written, or -1 if buf is too small. */
int hv_status_json(const hv_ctrl_t *c, const hv_snapshot_t *s, const hv_air_t *air, const char *board,
                   uint32_t uptime_s, const char *fw, char *buf, size_t len);
int hv_event_json(const hv_event_t *e, char *buf, size_t len);
int hv_reply_json(const char *id, hv_reason_t r, char *buf, size_t len);
