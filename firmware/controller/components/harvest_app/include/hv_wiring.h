/* The bench wiring: what is physically connected to this board. Set over the
 * serial port as one JSON document, never over MQTT, so no command can send
 * tap water to a zone set up for RODI. Zone settings (thresholds, doses,
 * hours, on or off) and probe calibration come from Home Assistant instead,
 * and a re-wire keeps them for zones and sensors that already existed. New
 * zones start switched off.
 *
 *   {"v":1, "board":"home-1", "max_pumps_at_once":1,
 *    "reservoirs":["RODI","Tap"],
 *    "sensors":[{"type":"capacitive", "valid":[200,26000],
 *                "temp_coeff":-40, "temp_ref_c10":200}, ...],
 *    "zones":[{"name":"Pot 1", "reservoir":1, "pump":1, "valve":2,
 *              "sensors":[1,2]}, ...],
 *    "nodes":[{"name":"Bench", "mac":"40:4c:ca:01:02:03",
 *              "key":"16 characters!!", "probes":[1,2,null,null]}, ...]}
 *
 * Grow areas, smart plugs and outlets may be added (all optional):
 *
 *    "plugs":[{"name":"Veg light", "mac":"a0:b1:c2:d3:e4:f5", "switch":0}, ...],
 *    "areas":[{"name":"Veg", "air":1}, ...],
 *    "outlets":[{"name":"Veg light", "area":1, "plug":1, "role":"light"},
 *               {"name":"Veg fan", "area":1, "out":9}, ...]
 *
 * and a zone may name its area with "area":1. An area's "air" is its air
 * sensor: 1 = the SHT45 at 0x44 (with the SCD41 for CO2), 2 = a second
 * SHT45 at 0x45. An outlet is one switched socket, a plug (by its number in
 * "plugs") or one of the board's own output channels ("out"), in one area.
 * Any number of outlets can share an area. "role" is what the outlet starts
 * as when it's new (light, heater, ac, humidifier, dehumidifier, exhaust,
 * fan or other; other if left out). After that its role and settings come
 * from Home Assistant, and a re-wire keeps them for an outlet of the same
 * name, so outlet names must differ; so do the rules (from Home Assistant)
 * that drive or read an outlet, and a rule whose outlet is no longer wired
 * is removed. An area's settings come from Home
 * Assistant too and are kept across a re-wire; a new area starts switched
 * off.
 *
 * Numbers for reservoirs, pumps, valves, sensors and probes count from 1;
 * "valve" may be left out. temp_coeff and temp_ref_c10 may be left out. A
 * node's "key" may be left out when that MAC is already paired. Wiring that
 * couldn't work (a pump shared without valves, a channel used twice, a
 * sensor fed by two probes) is refused as a whole. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "hv_ctrl.h"
#include "hv_nodes.h"
#include "hv_plugs.h"

#define HV_NODE_KEY_LEN 16
#define HV_AIR_SOURCES  2

typedef struct {
    char           board[HV_NAME_LEN];
    hv_board_cfg_t cfg;
    uint8_t        nnodes;
    hv_node_cfg_t  node[HV_NODES_MAX];
    char           node_key[HV_NODES_MAX][HV_NODE_KEY_LEN + 1];
    int8_t           zone_area[HV_ZONES_MAX];          /* -1: no area */
    hv_climate_cfg_t clim;                             /* areas and outlets: names, area, settings */
    uint8_t          area_air[HV_AREAS_MAX];           /* 1 or 2 */
    hv_act_t         outlet_act[HV_OUTLETS_MAX];       /* where each outlet is switched from */
    uint8_t          nplugs;
    hv_plug_cfg_t    plug[HV_PLUGS_MAX];
} hv_wiring_t;

/* Board names are MQTT topic parts: letters, digits, '-' and '_'. */
bool hv_board_name_ok(const char *name);

/* Apply a wiring document on top of w. On failure returns false, leaves w
 * as it was, and fills note with the first problem. */
bool hv_wiring_apply(hv_wiring_t *w, const char *json, size_t len, char *note, size_t note_len);

/* The wiring as JSON, in the same form, without the node keys. Returns the
 * length, or -1 if buf is too small. */
int hv_wiring_json(const hv_wiring_t *w, char *buf, size_t len);

/* The node table for hv_nodes_t from the wiring. */
void hv_wiring_nodes(const hv_wiring_t *w, hv_nodes_t *n);
