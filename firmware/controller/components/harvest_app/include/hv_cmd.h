/* MQTT commands to the controller, read and checked against
 * contract/schemas/cmd.schema.json, then carried out by the watering logic.
 *
 * Wiring (which reservoir, pump, valve and sensors a zone uses) can't be set
 * this way: that's the bench wiring, set over the serial port. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "hv_climate.h"
#include "hv_ctrl.h"

typedef struct {
    bool reply;          /* false: the id couldn't be read, so no reply can name it */
    bool cfg_changed;    /* a setting changed: save the config */
    bool clim_changed;   /* an area or outlet setting changed: save it */
    bool state_changed;  /* stop, resume or a lock cleared: save the persisted state */
    hv_reason_t reason;
} hv_cmd_result_t;

/* Carry out one command. Writes the reply JSON to reply (when result.reply)
 * and returns what happened. clim may be NULL on a board with no areas; the
 * area and outlet commands (area_set, area_name, area_preset, outlet_set,
 * outlet_name) then answer bad_args. */
hv_cmd_result_t hv_cmd_handle(hv_ctrl_t *c, hv_climate_t *clim, const hv_snapshot_t *s, const char *payload,
                              size_t len, char *reply, size_t reply_len);

/* The boot event, published once Wi-Fi and MQTT are up. reason is one of
 * the contract's: power_on, software, panic, watchdog, brownout, other.
 * Returns the length, or -1 for an unknown reason or a short buffer. */
int hv_boot_json(const char *reason, const char *fw, char *buf, size_t len);
