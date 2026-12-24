#include "hv_json.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>

typedef struct {
    char  *buf;
    size_t len, at;
    bool   over;
} out_t;

static void put(out_t *o, const char *fmt, ...)
{
    if (o->over) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->buf + o->at, o->len - o->at, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->len - o->at) {
        o->over = true;
        return;
    }
    o->at += (size_t)n;
}

static void put_num(out_t *o, const char *key, float v, int decimals)
{
    if (isnan(v)) {
        put(o, "\"%s\":null", key);
    } else {
        put(o, "\"%s\":%.*f", key, decimals, (double)v);
    }
}

static void put_tri(out_t *o, const char *key, hv_tri_t v)
{
    put(o, "\"%s\":%s", key, v == HV_UNKNOWN ? "null" : (v == HV_YES ? "true" : "false"));
}

/* Zone names come from Home Assistant; keep them to plain printable ASCII
 * without quotes or backslashes so the JSON stays valid. */
/* Names come from Home Assistant or the bench; keep them to plain printable
 * ASCII without quotes or backslashes so the JSON stays valid. */
static void put_str(out_t *o, const char *key, const char *str)
{
    put(o, "\"%s\":\"", key);
    for (const char *p = str; *p && p - str < HV_NAME_LEN; p++) {
        char ch = (*p >= 0x20 && *p < 0x7f && *p != '"' && *p != '\\') ? *p : '_';
        put(o, "%c", ch);
    }
    put(o, "\"");
}

static const char *state_str(hv_zstate_t s)
{
    switch (s) {
    case HV_Z_OFF: return "off";
    case HV_Z_IDLE: return "idle";
    case HV_Z_DOSING: return "dosing";
    case HV_Z_SOAKING: return "soaking";
    case HV_Z_LOCKED: return "locked";
    }
    return "off";
}

static const char *lock_str(uint8_t l)
{
    return l == HV_LOCK_NO_RISE ? "\"no_rise\"" : (l == HV_LOCK_LEAK ? "\"leak\"" : "null");
}

static const char *type_str(uint8_t t)
{
    switch (t) {
    case HV_SENS_RS485_VWC: return "rs485_vwc";
    case HV_SENS_LOAD_CELL: return "load_cell";
    case HV_SENS_TENSIOMETER: return "tensiometer";
    default: return "capacitive";
    }
}

static int finish(out_t *o)
{
    return o->over ? -1 : (int)o->at;
}

static const char *batt_str(hv_batt_t b)
{
    return b == HV_BATT_CRITICAL ? "critical" : b == HV_BATT_LOW ? "low" : "ok";
}

static void put_nodes(out_t *o, const hv_nodes_t *n, uint32_t now_s)
{
    put(o, "],\"unpaired_node_msgs\":%lu,\"nodes\":[", n ? (unsigned long)n->unknown : 0ul);
    for (int i = 0; n && i < n->n; i++) {
        const hv_node_cfg_t *c = &n->cfg[i];
        const hv_node_rt_t *rt = &n->rt[i];
        put(o, "%s{\"n\":%d,", i ? "," : "", i + 1);
        put_str(o, "name", c->name);
        put(o, ",\"on\":%s,\"probes\":[", c->enabled ? "true" : "false");
        for (int k = 0; k < c->nprobes && k < HV_LINK_PROBES_MAX; k++) {
            if (c->sensor[k] == HV_NODE_NO_SENSOR) {
                put(o, "%snull", k ? "," : "");
            } else {
                put(o, "%s%d", k ? "," : "", c->sensor[k] + 1);
            }
        }
        put(o, "],\"heard\":%s,", rt->heard ? "true" : "false");
        if (rt->heard) {
            put(o, "\"age_s\":%lu,\"battery_mv\":%u,\"battery\":\"%s\",\"missed\":%u,",
                (unsigned long)(now_s - rt->rx_s), rt->last.battery_mv, batt_str(hv_node_batt(&rt->last)),
                rt->last.missed);
        } else {
            put(o, "\"age_s\":null,\"battery_mv\":null,\"battery\":null,\"missed\":null,");
        }
        put(o, "\"dupes\":%lu,\"rejected\":%lu}", (unsigned long)rt->dupes, (unsigned long)rt->rejected);
    }
}

int hv_status_json(const hv_ctrl_t *c, const hv_snapshot_t *s, const hv_nodes_t *nodes, const hv_air_t *air,
                   const char *board,
                   uint32_t uptime_s, const char *fw, char *buf, size_t len)
{
    out_t o = {.buf = buf, .len = len};
    const hv_board_cfg_t *b = &c->cfg;
    put(&o, "{\"v\":1,");
    put_str(&o, "board", board);
    put(&o, ",\"uptime_s\":%lu,\"fw\":\"%s\",", (unsigned long)uptime_s, fw);
    if (s->leak_fitted) {
        put_tri(&o, "leak", s->leak);
    } else {
        put(&o, "\"leak\":null");
    }
    put(&o, ",\"leak_latched\":%s,\"stopped\":%s,", c->p.leak_latched ? "true" : "false",
        c->p.stopped ? "true" : "false");

    put(&o, "\"outputs_on\":[");
    bool first = true;
    for (int ch = 0; ch < HV_OUTPUTS_MAX; ch++) {
        if (c->out[ch]) {
            put(&o, "%s%d", first ? "" : ",", ch + 1);
            first = false;
        }
    }
    put(&o, "],\"air\":{");
    put_num(&o, "temp_c", air->temp_c, 1);
    put(&o, ",");
    put_num(&o, "rh_pct", air->rh_pct, 1);
    put(&o, ",");
    put_num(&o, "co2_ppm", air->co2_ppm, 0);
    put(&o, "},\"reservoirs\":[");
    for (int r = 0; r < b->nreservoirs; r++) {
        put(&o, "%s{\"n\":%d,", r ? "," : "", r + 1);
        put_str(&o, "name", b->res[r].name);
        put(&o, ",");
        put_tri(&o, "low", s->res_low[r]);
        put(&o, "}");
    }

    put(&o, "],\"sensors\":[");
    for (int k = 0; k < b->nsensors; k++) {
        int pct = hv_sensor_pct(&b->sensor[k], s->sensor[k]);
        put(&o, "%s{\"n\":%d,\"type\":\"%s\",", k ? "," : "", k + 1, type_str(b->sensor[k].type));
        if (s->sensor[k].ok) {
            put(&o, "\"raw\":%ld,", (long)s->sensor[k].raw);
        } else {
            put(&o, "\"raw\":null,");
        }
        if (s->sensor[k].ok) {
            put(&o, "\"age_s\":%lu,", (unsigned long)s->sensor[k].age_s);
        } else {
            put(&o, "\"age_s\":null,");
        }
        if (pct >= 0) {
            put(&o, "\"ok\":true,\"pct\":%d,", pct);
        } else {
            put(&o, "\"ok\":false,\"pct\":null,");
        }
        put(&o, "\"cal_dry\":%ld,\"cal_wet\":%ld}", (long)b->sensor[k].cal_dry, (long)b->sensor[k].cal_wet);
    }
    put_nodes(&o, nodes, s->now_s);

    put(&o, "],\"zones\":[");
    for (int i = 0; i < b->nzones; i++) {
        const hv_zone_cfg_t *z = &b->zone[i];
        const hv_zone_rt_t *rt = &c->rt[i];
        int pct = hv_zone_pct(c, s, i);
        put(&o, "%s{\"n\":%d,", i ? "," : "", i + 1);
        put_str(&o, "name", z->name);
        put(&o, ",\"on\":%s,\"state\":\"%s\",\"reservoir\":%d,\"sensors\":[", z->enabled ? "true" : "false",
            state_str(rt->state), z->reservoir + 1);
        for (int k = 0; k < z->nsensors; k++) {
            put(&o, "%s%d", k ? "," : "", z->sensor[k] + 1);
        }
        put(&o, "],\"sensors_ok\":%d,\"probes_disagree\":%s,", hv_zone_sensors_ok(c, s, i),
            hv_zone_disagree(c, s, i) ? "true" : "false");
        if (pct >= 0) {
            put(&o, "\"moisture_pct\":%d,", pct);
        } else {
            put(&o, "\"moisture_pct\":null,");
        }
        put(&o, "\"water_below_pct\":%u,\"dose_s\":%u,\"doses_today\":%u,\"pump_s_today\":%u,",
            z->water_below_pct, z->dose_s, c->p.doses_today[i], c->p.pump_s_today[i]);
        if (rt->dosed_once) {
            put(&o, "\"last_dose_s_ago\":%lu,", (unsigned long)(s->now_s - rt->last_dose_end_s));
        } else {
            put(&o, "\"last_dose_s_ago\":null,");
        }
        put(&o, "\"lock\":%s}", lock_str(c->p.lock[i]));
    }
    put(&o, "]}");
    return finish(&o);
}

int hv_event_json(const hv_event_t *e, char *buf, size_t len)
{
    out_t o = {.buf = buf, .len = len};
    switch (e->type) {
    case HV_EV_DOSE_DONE:
        put(&o, "{\"v\":1,\"ev\":\"dose_done\",\"zone\":%d,\"s\":%ld,\"manual\":%s,\"cut_short\":%s}",
            e->zone + 1, (long)e->a, e->b ? "true" : "false", e->c ? "true" : "false");
        break;
    case HV_EV_SOAK_RESULT:
        put(&o, "{\"v\":1,\"ev\":\"soak_result\",\"zone\":%d,\"before_pct\":%ld,\"after_pct\":%ld,\"rose\":%s}",
            e->zone + 1, (long)e->a, (long)e->b, e->c ? "true" : "false");
        break;
    case HV_EV_LOCK:
        put(&o, "{\"v\":1,\"ev\":\"lock\",\"zone\":%d,\"lock\":%s}", e->zone + 1, lock_str((uint8_t)e->a));
        break;
    case HV_EV_LOCK_CLEARED:
        put(&o, "{\"v\":1,\"ev\":\"lock_cleared\",\"zone\":%d}", e->zone + 1);
        break;
    case HV_EV_STOP:
        put(&o, "{\"v\":1,\"ev\":\"stop\",\"by\":\"%s\"}",
            e->a == HV_STOP_BY_BUTTON ? "button" : e->a == HV_STOP_BY_OUTPUT_FAULT ? "output_fault" : "command");
        break;
    case HV_EV_RESUME:
        put(&o, "{\"v\":1,\"ev\":\"resume\"}");
        break;
    }
    return finish(&o);
}

/* Same rule as the contract's command id: 1 to 36 of A-Z a-z 0-9 _ . : - */
static bool id_ok(const char *id)
{
    size_t n = 0;
    for (const char *p = id; *p; p++, n++) {
        char ch = *p;
        bool good = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                    ch == '_' || ch == '.' || ch == ':' || ch == '-';
        if (!good || n >= 36) {
            return false;
        }
    }
    return n > 0;
}

int hv_reply_json(const char *id, hv_reason_t r, char *buf, size_t len)
{
    out_t o = {.buf = buf, .len = len};
    if (id == NULL || !id_ok(id)) {
        return -1;
    }
    if (r == HV_OK) {
        put(&o, "{\"v\":1,\"id\":\"%s\",\"ok\":true}", id);
    } else {
        put(&o, "{\"v\":1,\"id\":\"%s\",\"ok\":false,\"reason\":\"%s\"}", id, hv_reason_str(r));
    }
    return finish(&o);
}
