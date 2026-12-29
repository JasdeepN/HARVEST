/* The sensor gateway: battery sensor nodes in by ESP-NOW, their readings out
 * to Ark by MQTT, and nothing else.
 *
 * Each node sends every report to the garden controller and to the gateway,
 * on its own, so the two don't depend on each other: sensor nodes and a
 * gateway work with no pump hardware at all, and the controller keeps
 * watering by what it hears itself when the gateway, Wi-Fi or Ark is down.
 * The gateway never waters and takes no commands.
 *
 * Pairing and the sequence check are the controller's own (hv_nodes.c): a
 * node is known by MAC and its own key, and a report whose number isn't
 * newer than the last one taken is dropped, so a repeat or a recording
 * played back changes nothing.
 *
 * Plain C, no ESP-IDF, so the host tests run all of it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hv_nodes.h"

#define GW_NODES_MAX     HV_NODES_MAX
#define GW_KEY_LEN       16
#define GW_WIRING_MAX    4000   /* bytes of wiring JSON kept in flash */
/* How often the readings go out when no report has come in, so ages and a
 * quiet node still show. Every report taken goes out at once. */
#define GW_PUBLISH_EVERY_S 30

typedef struct {
    char          board[HV_NAME_LEN];   /* its MQTT name and login: harvest/<board>/readings */
    uint8_t       nnodes;
    hv_node_cfg_t node[GW_NODES_MAX];   /* sensor[k]: the garden sensor probe k feeds, or HV_NODE_NO_SENSOR */
    char          key[GW_NODES_MAX][GW_KEY_LEN + 1];
} gw_wiring_t;

/* Set the wiring from one JSON document, the controller's "nodes" block with
 * the gateway's own board name:
 *
 *   {"v":1, "board":"home-gw",
 *    "nodes":[{"name":"Bench", "mac":"40:4c:ca:01:02:03",
 *              "key":"16 characters!!", "probes":[1,2,3,4,5,6,7,8]}]}
 *
 * "probes" has one item per probe on the node: the garden sensor number it
 * feeds on the controller (1-32), or null. It only labels the readings, so
 * Ark can show them by plant. A key may be left out for a MAC already
 * paired. On any problem returns false, leaves w as it was and says why. */
bool gw_wiring_apply(gw_wiring_t *w, const char *json, size_t len, char *note, size_t note_len);

/* The wiring in the same form. Printed without the keys; with them only
 * for the gateway's own flash. Returns the length, or -1 if buf is too
 * small. */
int gw_wiring_json(const gw_wiring_t *w, bool keys, char *buf, size_t len);

/* The node table for hv_nodes_rx(). */
void gw_nodes(const gw_wiring_t *w, hv_nodes_t *n);

/* The harvest.readings message (contract/schemas). Returns the length, or -1
 * if buf is too small. */
int gw_readings_json(const gw_wiring_t *w, const hv_nodes_t *n, uint32_t now_s, uint32_t uptime_s,
                     const char *fw, char *buf, size_t len);

/* Publish now? Yes when a report was just taken, or when GW_PUBLISH_EVERY_S
 * has passed since the last publish. */
bool gw_publish_due(bool taken, uint32_t now_s, uint32_t last_pub_s, bool published_before);
