#include "gw.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hv_jr.h"
#include "hv_limits.h"
#include "hv_wiring.h"

static void say(char *note, size_t nl, const char *fmt, ...)
{
    if (!note || !nl) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(note, nl, fmt, ap);
    va_end(ap);
}

static bool text_ok(const char *s)
{
    for (; *s; s++) {
        if (*s < 0x20 || *s > 0x7e || *s == '"' || *s == '\\') return false;
    }
    return true;
}

static bool parse_mac(const char *s, uint8_t mac[6])
{
    if (strlen(s) != 17) return false;
    bool any = false;
    for (int i = 0; i < 6; i++) {
        unsigned v = 0;
        for (int j = 0; j < 2; j++) {
            char c = s[i * 3 + j];
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return false;
            v = v * 16 + (unsigned)d;
        }
        if (i < 5 && s[i * 3 + 2] != ':') return false;
        mac[i] = (uint8_t)v;
        any = any || v;
    }
    return any;
}

#define TOK_MAX 512

bool gw_wiring_apply(gw_wiring_t *w, const char *p, size_t len, char *note, size_t nl)
{
    static hv_jr_tok_t t[TOK_MAX];
    static gw_wiring_t next;
    if (len > GW_WIRING_MAX || hv_jr_parse(p, len, t, TOK_MAX) < 0) {
        say(note, nl, "not one JSON object of at most %d bytes", GW_WIRING_MAX);
        return false;
    }
    static const char *const top[] = {"v", "board", "nodes", NULL};
    int32_t v;
    if (t[0].type != HV_JR_OBJ || !hv_jr_keys_only(p, t, 0, top) || !hv_jr_int(p, t, hv_jr_get(p, t, 0, "v"), &v) ||
        v != 1) {
        say(note, nl, "not a gateway wiring object (v 1, board, nodes), or a key it doesn't know");
        return false;
    }
    memset(&next, 0, sizeof next);
    if (!hv_jr_str(p, t, hv_jr_get(p, t, 0, "board"), next.board, sizeof next.board) ||
        !hv_board_name_ok(next.board)) {
        say(note, nl, "board: 1-23 letters, digits, - or _");
        return false;
    }
    int nod = hv_jr_get(p, t, 0, "nodes");
    if (nod < 0 || t[nod].type != HV_JR_ARR || t[nod].count < 1 || t[nod].count > GW_NODES_MAX) {
        say(note, nl, "nodes: a list of 1 to %d", GW_NODES_MAX);
        return false;
    }
    next.nnodes = (uint8_t)t[nod].count;
    for (int i = 0; i < next.nnodes; i++) {
        static const char *const keys[] = {"name", "mac", "key", "probes", NULL};
        int o = hv_jr_item(t, nod, i);
        hv_node_cfg_t *n = &next.node[i];
        char mac[18];
        int pr = o < 0 ? -1 : hv_jr_get(p, t, o, "probes");
        if (o < 0 || t[o].type != HV_JR_OBJ || !hv_jr_keys_only(p, t, o, keys) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, o, "name"), n->name, sizeof n->name) || !n->name[0] ||
            !text_ok(n->name) || !hv_jr_str(p, t, hv_jr_get(p, t, o, "mac"), mac, sizeof mac) ||
            !parse_mac(mac, n->mac) || pr < 0 || t[pr].type != HV_JR_ARR || t[pr].count < 1 ||
            t[pr].count > HV_LINK_PROBES_MAX) {
            say(note, nl, "node %d: name, mac AA:BB:CC:DD:EE:FF (not all zero), and 1-%d probes", i + 1,
                HV_LINK_PROBES_MAX);
            return false;
        }
        n->enabled = true;
        n->nprobes = (uint8_t)t[pr].count;
        for (int k = 0; k < n->nprobes; k++) {
            int it = hv_jr_item(t, pr, k);
            int32_t s;
            if (t[it].type == HV_JR_NULL) {
                n->sensor[k] = HV_NODE_NO_SENSOR;
            } else if (hv_jr_int(p, t, it, &s) && s >= 1 && s <= HV_SENSORS_MAX) {
                n->sensor[k] = (uint8_t)(s - 1);
            } else {
                say(note, nl, "node %d: probe %d must be a sensor number 1-%d or null", i + 1, k + 1, HV_SENSORS_MAX);
                return false;
            }
        }
        int kt = hv_jr_get(p, t, o, "key");
        if (kt >= 0) {
            if (!hv_jr_str(p, t, kt, next.key[i], sizeof next.key[i]) || strlen(next.key[i]) != GW_KEY_LEN ||
                !text_ok(next.key[i])) {
                say(note, nl, "node %d: key must be 16 plain characters", i + 1);
                return false;
            }
        } else {
            /* Left out: keep the key of the node already paired with this MAC. */
            int j = 0;
            while (j < w->nnodes && memcmp(w->node[j].mac, n->mac, 6) != 0) j++;
            if (j == w->nnodes || strlen(w->key[j]) != GW_KEY_LEN) {
                say(note, nl, "node %d: a new node needs its 16-character key", i + 1);
                return false;
            }
            memcpy(next.key[i], w->key[j], sizeof next.key[i]);
        }
    }
    /* The same rules as the controller's: no MAC twice, no sensor label twice. */
    static hv_nodes_t chk;
    gw_nodes(&next, &chk);
    hv_nodes_sanitize(&chk, HV_SENSORS_MAX);
    for (int i = 0; i < next.nnodes; i++) {
        if (!chk.cfg[i].enabled) {
            say(note, nl, "node %d: its MAC, or a probe's sensor number, is already used", i + 1);
            return false;
        }
    }
    *w = next;
    return true;
}

typedef struct {
    char  *buf;
    size_t len, at;
    bool   over;
} out_t;

static void put(out_t *o, const char *fmt, ...)
{
    if (o->over) return;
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

int gw_wiring_json(const gw_wiring_t *w, bool keys, char *buf, size_t len)
{
    out_t o = {.buf = buf, .len = len};
    put(&o, "{\"v\":1,\"board\":\"%s\",\"nodes\":[", w->board);
    for (int i = 0; i < w->nnodes; i++) {
        const hv_node_cfg_t *n = &w->node[i];
        put(&o, "%s{\"name\":\"%s\",\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",", i ? "," : "", n->name,
            n->mac[0], n->mac[1], n->mac[2], n->mac[3], n->mac[4], n->mac[5]);
        if (keys) put(&o, "\"key\":\"%s\",", w->key[i]);
        put(&o, "\"probes\":[");
        for (int k = 0; k < n->nprobes; k++) {
            if (n->sensor[k] == HV_NODE_NO_SENSOR) {
                put(&o, "%snull", k ? "," : "");
            } else {
                put(&o, "%s%d", k ? "," : "", n->sensor[k] + 1);
            }
        }
        put(&o, "]}");
    }
    put(&o, "]}");
    return o.over ? -1 : (int)o.at;
}

void gw_nodes(const gw_wiring_t *w, hv_nodes_t *n)
{
    memset(n, 0, sizeof *n);
    n->n = w->nnodes > HV_NODES_MAX ? HV_NODES_MAX : w->nnodes;
    for (int i = 0; i < n->n; i++) n->cfg[i] = w->node[i];
}

static const char *batt_str(hv_batt_t b)
{
    return b == HV_BATT_CRITICAL ? "critical" : b == HV_BATT_LOW ? "low" : "ok";
}

int gw_readings_json(const gw_wiring_t *w, const hv_nodes_t *n, uint32_t now_s, uint32_t uptime_s, const char *fw,
                     char *buf, size_t len)
{
    out_t o = {.buf = buf, .len = len};
    put(&o, "{\"v\":1,\"board\":\"%s\",\"uptime_s\":%lu,\"fw\":\"%s\",\"unpaired_node_msgs\":%lu,\"nodes\":[", w->board,
        (unsigned long)uptime_s, fw, (unsigned long)n->unknown);
    for (int i = 0; i < n->n; i++) {
        const hv_node_cfg_t *c = &n->cfg[i];
        const hv_node_rt_t *rt = &n->rt[i];
        uint32_t age = rt->heard ? now_s - rt->rx_s : 0;
        bool fresh = rt->heard && age <= HV_READING_MAX_AGE_S;
        put(&o, "%s{\"n\":%d,\"name\":\"%s\",\"heard\":%s,", i ? "," : "", i + 1, c->name, rt->heard ? "true" : "false");
        if (rt->heard) {
            put(&o, "\"age_s\":%lu,\"battery_mv\":%u,\"battery\":\"%s\",", (unsigned long)age, rt->last.battery_mv,
                batt_str(hv_node_batt(&rt->last)));
            if (rt->last.temp_c10 == HV_LINK_TEMP_UNKNOWN) {
                put(&o, "\"temp_c\":null,");
            } else {
                int t = rt->last.temp_c10;
                put(&o, "\"temp_c\":%s%d.%d,", t < 0 ? "-" : "", (t < 0 ? -t : t) / 10, (t < 0 ? -t : t) % 10);
            }
            put(&o, "\"missed\":%u,", rt->last.missed);
        } else {
            put(&o, "\"age_s\":null,\"battery_mv\":null,\"battery\":null,\"temp_c\":null,\"missed\":null,");
        }
        put(&o, "\"dupes\":%lu,\"rejected\":%lu,\"probes\":[", (unsigned long)rt->dupes, (unsigned long)rt->rejected);
        for (int k = 0; k < c->nprobes && k < HV_LINK_PROBES_MAX; k++) {
            put(&o, "%s{\"n\":%d,\"sensor\":", k ? "," : "", k + 1);
            if (c->sensor[k] == HV_NODE_NO_SENSOR) {
                put(&o, "null");
            } else {
                put(&o, "%d", c->sensor[k] + 1);
            }
            if (rt->heard) {
                /* A flagged probe keeps its raw value, so a bad one can be seen. */
                bool ok = fresh && ((rt->last.ok_mask >> k) & 1);
                put(&o, ",\"raw\":%u,\"ok\":%s}", rt->last.raw[k], ok ? "true" : "false");
            } else {
                put(&o, ",\"raw\":null,\"ok\":false}");
            }
        }
        put(&o, "]}");
    }
    put(&o, "]}");
    return o.over ? -1 : (int)o.at;
}

bool gw_publish_due(bool taken, uint32_t now_s, uint32_t last_pub_s, bool published_before)
{
    return taken || !published_before || now_s - last_pub_s >= GW_PUBLISH_EVERY_S;
}
