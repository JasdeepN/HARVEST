/* Battery sensor nodes as the controller sees them.
 *
 * Each node is paired by its MAC address and has up to 8 probes. Each probe
 * feeds one of the board's sensor slots, so a zone doesn't care whether its
 * probe is wired to the board or sits on a node across the room. The radio
 * task hands every ESP-NOW message to hv_nodes_rx(); the main loop calls
 * hv_nodes_fill() before hv_step() so the watering logic sees each probe's
 * latest reading and how old it is.
 *
 * The node only measures. Every watering decision stays on the controller,
 * and a node that goes quiet makes its readings age out (HV_READING_MAX_AGE_S)
 * so its pots stop auto-watering rather than water on an old dry reading.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hv_ctrl.h"
#include "hv_link.h"

#define HV_NODES_MAX        16
#define HV_NODE_NO_SENSOR   0xFF

/* Battery levels, in mV, for one Li-ion cell. The node uses the same numbers
 * to decide when to sleep to protect the cell. */
#define HV_NODE_BATT_LOW_MV       3500
#define HV_NODE_BATT_CRITICAL_MV  3300

typedef struct {
    bool    enabled;
    char    name[HV_NAME_LEN];
    uint8_t mac[6];
    uint8_t nprobes;
    uint8_t sensor[HV_LINK_PROBES_MAX];   /* board sensor slot per probe, or HV_NODE_NO_SENSOR */
} hv_node_cfg_t;

typedef struct {
    bool     heard;          /* a report arrived since the controller booted */
    uint32_t rx_s;           /* when it arrived */
    hv_link_report_t last;
    uint32_t dupes;          /* repeats of a report already taken (lost acks, replays) */
    uint32_t rejected;       /* messages from this node that didn't decode or didn't fit */
} hv_node_rt_t;

typedef struct {
    uint8_t       n;
    hv_node_cfg_t cfg[HV_NODES_MAX];
    hv_node_rt_t  rt[HV_NODES_MAX];
    uint32_t      unknown;   /* messages from a MAC that isn't paired */
} hv_nodes_t;

typedef enum {
    HV_NODE_RX_TAKEN = 0,
    HV_NODE_RX_UNKNOWN,      /* not a paired node */
    HV_NODE_RX_BAD,          /* didn't decode, or has a different probe count than configured */
    HV_NODE_RX_DUPLICATE,    /* sequence number not newer than the last one taken */
} hv_node_rx_t;

/* Fix a node table that can't work: a node is switched off if its MAC is
 * zero or used by another node, its probe count is out of range, or a probe
 * points past the board's sensors or at a slot another probe already feeds.
 * Returns true if anything changed. */
bool hv_nodes_sanitize(hv_nodes_t *n, int board_sensors);

/* Clears what was heard, so after a reboot nothing old is trusted. */
void hv_nodes_init(hv_nodes_t *n);

hv_node_rx_t hv_nodes_rx(hv_nodes_t *n, const uint8_t mac[6], const uint8_t *data, size_t len, uint32_t now_s);

/* Write each node probe's reading into its sensor slot. A node not heard
 * since boot gives a failed read; a probe the node flagged gives a failed
 * read; otherwise the median raw value, its age and the node's temperature. */
void hv_nodes_fill(const hv_nodes_t *n, uint32_t now_s, hv_snapshot_t *s);

typedef enum { HV_BATT_OK, HV_BATT_LOW, HV_BATT_CRITICAL } hv_batt_t;
hv_batt_t hv_node_batt(const hv_link_report_t *r);
