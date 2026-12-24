#include "hv_nodes.h"

#include <string.h>

static const uint8_t zero_mac[6];

bool hv_nodes_sanitize(hv_nodes_t *n, int board_sensors)
{
    bool changed = false;
    bool fed[HV_SENSORS_MAX] = {false};
    if (n->n > HV_NODES_MAX) {
        n->n = HV_NODES_MAX;
        changed = true;
    }
    for (int i = 0; i < n->n; i++) {
        hv_node_cfg_t *c = &n->cfg[i];
        c->name[HV_NAME_LEN - 1] = '\0';
        if (!c->enabled) {
            continue;
        }
        bool bad = memcmp(c->mac, zero_mac, 6) == 0 || c->nprobes < 1 || c->nprobes > HV_LINK_PROBES_MAX;
        for (int j = 0; j < i && !bad; j++) {
            bad = n->cfg[j].enabled && memcmp(n->cfg[j].mac, c->mac, 6) == 0;
        }
        bool mine[HV_SENSORS_MAX] = {false};
        for (int k = 0; k < c->nprobes && !bad; k++) {
            uint8_t si = c->sensor[k];
            if (si == HV_NODE_NO_SENSOR) {
                continue;
            }
            bad = si >= board_sensors || si >= HV_SENSORS_MAX || fed[si] || mine[si];
            if (!bad) {
                mine[si] = true;
            }
        }
        if (bad) {
            c->enabled = false;
            changed = true;
            continue;
        }
        for (int k = 0; k < HV_SENSORS_MAX; k++) {
            fed[k] = fed[k] || mine[k];
        }
    }
    return changed;
}

void hv_nodes_init(hv_nodes_t *n)
{
    memset(n->rt, 0, sizeof n->rt);
    n->unknown = 0;
}

hv_node_rx_t hv_nodes_rx(hv_nodes_t *n, const uint8_t mac[6], const uint8_t *data, size_t len, uint32_t now_s)
{
    int i = 0;
    while (i < n->n && !(n->cfg[i].enabled && memcmp(n->cfg[i].mac, mac, 6) == 0)) {
        i++;
    }
    if (i == n->n) {
        n->unknown++;
        return HV_NODE_RX_UNKNOWN;
    }
    hv_node_rt_t *rt = &n->rt[i];
    hv_link_report_t r;
    if (hv_link_decode(data, len, &r) != HV_LINK_OK || r.nprobes != n->cfg[i].nprobes) {
        rt->rejected++;
        return HV_NODE_RX_BAD;
    }
    if (rt->heard && r.seq <= rt->last.seq) {
        rt->dupes++;
        return HV_NODE_RX_DUPLICATE;
    }
    rt->heard = true;
    rt->rx_s = now_s;
    rt->last = r;
    return HV_NODE_RX_TAKEN;
}

void hv_nodes_fill(const hv_nodes_t *n, uint32_t now_s, hv_snapshot_t *s)
{
    for (int i = 0; i < n->n; i++) {
        const hv_node_cfg_t *c = &n->cfg[i];
        const hv_node_rt_t *rt = &n->rt[i];
        if (!c->enabled) {
            continue;
        }
        for (int k = 0; k < c->nprobes; k++) {
            uint8_t si = c->sensor[k];
            if (si == HV_NODE_NO_SENSOR || si >= HV_SENSORS_MAX) {
                continue;
            }
            hv_reading_t *r = &s->sensor[si];
            if (!rt->heard) {
                *r = (hv_reading_t){.ok = false, .temp_c10 = HV_TEMP_UNKNOWN};
                continue;
            }
            r->ok = (rt->last.ok_mask >> k) & 1;
            r->raw = rt->last.raw[k];
            r->age_s = now_s - rt->rx_s;
            r->temp_c10 = rt->last.temp_c10 == HV_LINK_TEMP_UNKNOWN ? HV_TEMP_UNKNOWN : rt->last.temp_c10;
        }
    }
}

hv_batt_t hv_node_batt(const hv_link_report_t *r)
{
    if ((r->flags & HV_LINK_F_BATT_CRITICAL) || r->battery_mv < HV_NODE_BATT_CRITICAL_MV) {
        return HV_BATT_CRITICAL;
    }
    if ((r->flags & HV_LINK_F_BATT_LOW) || r->battery_mv < HV_NODE_BATT_LOW_MV) {
        return HV_BATT_LOW;
    }
    return HV_BATT_OK;
}
