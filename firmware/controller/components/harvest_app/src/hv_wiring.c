#include "hv_wiring.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hv_jr.h"

#define WIRING_TOKENS 1600

/* Settings a new zone starts with. It starts off: switching it on is a
 * deliberate step in Home Assistant once its probes are calibrated. */
static hv_zone_cfg_t new_zone(void)
{
    hv_zone_cfg_t z;
    memset(&z, 0, sizeof z);
    z.enabled = false;
    z.valve_out = -1;
    z.water_below_pct = 30;
    z.dose_s = 10;
    z.soak_s = 1800;
    z.max_doses_day = 6;
    z.no_rise_limit = 3;
    z.min_rise_pct = 3;
    z.disagree_pct = 25;
    return z;
}

static void say(char *note, size_t len, const char *fmt, ...)
{
    if (!note || !len) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(note, len, fmt, ap);
    va_end(ap);
}

bool hv_board_name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n < 1 || n >= HV_NAME_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

static bool text_ok(const char *s)
{
    for (; *s; s++) {
        if (*s < 0x20 || *s > 0x7e || *s == '"' || *s == '\\') return false;
    }
    return true;
}

/* A number counting from 1, up to hi, as an index. */
static bool index_of(const char *p, const hv_jr_tok_t *t, int tok, int hi, int *out)
{
    int32_t v;
    if (!hv_jr_int(p, t, tok, &v) || v < 1 || v > hi) return false;
    *out = (int)v - 1;
    return true;
}

static bool parse_mac(const char *s, uint8_t mac[6])
{
    if (strlen(s) != 17) return false;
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
    }
    return true;
}

static const struct { const char *name; hv_sens_type_t type; } TYPES[] = {
    {"capacitive", HV_SENS_CAPACITIVE}, {"rs485_vwc", HV_SENS_RS485_VWC},
    {"load_cell", HV_SENS_LOAD_CELL}, {"tensiometer", HV_SENS_TENSIOMETER},
};

static bool parse_climate(hv_wiring_t *w, const char *p, const hv_jr_tok_t *t, int are, char *note, size_t nl);

static bool parse(hv_wiring_t *w, const char *p, const hv_jr_tok_t *t, char *note, size_t nl)
{
    static const char *const top[] = {"v", "board", "max_pumps_at_once", "reservoirs", "sensors", "zones", "nodes",
                                      "plugs", "areas", "outlets", NULL};
    int32_t v;
    if (t[0].type != HV_JR_OBJ || !hv_jr_keys_only(p, t, 0, top)) {
        say(note, nl, "not a wiring object, or a key it doesn't know");
        return false;
    }
    if (!hv_jr_int(p, t, hv_jr_get(p, t, 0, "v"), &v) || v != 1) {
        say(note, nl, "v must be 1");
        return false;
    }
    if (!hv_jr_str(p, t, hv_jr_get(p, t, 0, "board"), w->board, sizeof w->board) || !hv_board_name_ok(w->board)) {
        say(note, nl, "board: 1-23 letters, digits, - or _");
        return false;
    }
    if (!hv_jr_int(p, t, hv_jr_get(p, t, 0, "max_pumps_at_once"), &v) || v < 1 || v > HV_PUMPS_AT_ONCE_MAX) {
        say(note, nl, "max_pumps_at_once: 1-%d", HV_PUMPS_AT_ONCE_MAX);
        return false;
    }
    hv_board_cfg_t *b = &w->cfg;
    b->max_pumps_at_once = (uint8_t)v;

    int res = hv_jr_get(p, t, 0, "reservoirs");
    if (res < 0 || t[res].type != HV_JR_ARR || t[res].count < 1 || t[res].count > HV_RESERVOIRS_MAX) {
        say(note, nl, "reservoirs: a list of 1-%d names", HV_RESERVOIRS_MAX);
        return false;
    }
    b->nreservoirs = (uint8_t)t[res].count;
    for (int i = 0; i < b->nreservoirs; i++) {
        if (!hv_jr_str(p, t, hv_jr_item(t, res, i), b->res[i].name, sizeof b->res[i].name) ||
            !b->res[i].name[0] || !text_ok(b->res[i].name)) {
            say(note, nl, "reservoir %d: a name of 1-23 plain characters", i + 1);
            return false;
        }
    }

    int sen = hv_jr_get(p, t, 0, "sensors");
    if (sen < 0 || t[sen].type != HV_JR_ARR || t[sen].count > HV_SENSORS_MAX) {
        say(note, nl, "sensors: a list of up to %d", HV_SENSORS_MAX);
        return false;
    }
    int old_sensors = b->nsensors;
    b->nsensors = (uint8_t)t[sen].count;
    for (int k = 0; k < b->nsensors; k++) {
        static const char *const keys[] = {"type", "valid", "temp_coeff", "temp_ref_c10", NULL};
        int o = hv_jr_item(t, sen, k);
        hv_sensor_cfg_t *sc = &b->sensor[k];
        hv_sensor_cfg_t keep = k < old_sensors ? *sc : (hv_sensor_cfg_t){0};
        int ty = hv_jr_get(p, t, o, "type"), va = hv_jr_get(p, t, o, "valid");
        bool typed = false;
        for (size_t i = 0; i < sizeof TYPES / sizeof TYPES[0]; i++) {
            if (hv_jr_is(p, t, ty, TYPES[i].name)) {
                sc->type = TYPES[i].type;
                typed = true;
            }
        }
        int32_t lo, hi, coeff = 0, ref = 200;
        int tc = hv_jr_get(p, t, o, "temp_coeff"), tr = hv_jr_get(p, t, o, "temp_ref_c10");
        if (!hv_jr_keys_only(p, t, o, keys) || !typed || va < 0 || t[va].type != HV_JR_ARR || t[va].count != 2 ||
            !hv_jr_int(p, t, hv_jr_item(t, va, 0), &lo) || !hv_jr_int(p, t, hv_jr_item(t, va, 1), &hi) || lo >= hi ||
            (tc >= 0 && (!hv_jr_int(p, t, tc, &coeff) || coeff < INT16_MIN || coeff > INT16_MAX)) ||
            (tr >= 0 && (!hv_jr_int(p, t, tr, &ref) || ref < -400 || ref > 1000))) {
            say(note, nl, "sensor %d: type, valid [low, high], and optional temp_coeff and temp_ref_c10", k + 1);
            return false;
        }
        sc->valid_min = lo;
        sc->valid_max = hi;
        sc->temp_coeff = (int16_t)coeff;
        sc->temp_ref_c10 = (int16_t)ref;
        /* Calibration is kept for a sensor of the same type; anything else
         * starts uncalibrated, which reads as a fault until it's calibrated. */
        bool same = k < old_sensors && keep.type == sc->type;
        sc->cal_dry = same ? keep.cal_dry : 0;
        sc->cal_wet = same ? keep.cal_wet : 0;
    }

    int zon = hv_jr_get(p, t, 0, "zones");
    if (zon < 0 || t[zon].type != HV_JR_ARR || t[zon].count > HV_ZONES_MAX) {
        say(note, nl, "zones: a list of up to %d", HV_ZONES_MAX);
        return false;
    }
    int old_zones = b->nzones;
    b->nzones = (uint8_t)t[zon].count;
    int are = hv_jr_get(p, t, 0, "areas");
    if (are >= 0 && (t[are].type != HV_JR_ARR || t[are].count > HV_AREAS_MAX)) {
        say(note, nl, "areas: a list of up to %d", HV_AREAS_MAX);
        return false;
    }
    int nareas = are >= 0 ? t[are].count : 0;
    for (int i = 0; i < b->nzones; i++) {
        static const char *const keys[] = {"name", "reservoir", "pump", "valve", "sensors", "area", NULL};
        int o = hv_jr_item(t, zon, i), at = hv_jr_get(p, t, o, "area"), area = -1;
        if (at >= 0 && !index_of(p, t, at, nareas, &area)) {
            say(note, nl, "zone %d: area must be one of the %d areas", i + 1, nareas);
            return false;
        }
        w->zone_area[i] = (int8_t)area;
        hv_zone_cfg_t z = i < old_zones ? b->zone[i] : new_zone();
        int r, pump, valve = -1, ss = hv_jr_get(p, t, o, "sensors"), vt = hv_jr_get(p, t, o, "valve");
        if (!hv_jr_keys_only(p, t, o, keys) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, o, "name"), z.name, sizeof z.name) || !z.name[0] || !text_ok(z.name) ||
            !index_of(p, t, hv_jr_get(p, t, o, "reservoir"), b->nreservoirs, &r) ||
            !index_of(p, t, hv_jr_get(p, t, o, "pump"), HV_OUTPUTS_MAX, &pump) ||
            (vt >= 0 && !index_of(p, t, vt, HV_OUTPUTS_MAX, &valve)) || ss < 0 || t[ss].type != HV_JR_ARR ||
            t[ss].count < 1 || t[ss].count > HV_ZONE_SENSORS_MAX) {
            say(note, nl, "zone %d: name, reservoir, pump, optional valve, and 1-%d sensors", i + 1, HV_ZONE_SENSORS_MAX);
            return false;
        }
        z.nsensors = (uint8_t)t[ss].count;
        for (int k = 0; k < z.nsensors; k++) {
            int si;
            if (!index_of(p, t, hv_jr_item(t, ss, k), b->nsensors, &si)) {
                say(note, nl, "zone %d: sensor %d isn't one of the %d sensors", i + 1, k + 1, b->nsensors);
                return false;
            }
            z.sensor[k] = (uint8_t)si;
        }
        z.reservoir = (uint8_t)r;
        z.pump_out = (int8_t)pump;
        z.valve_out = (int8_t)valve;
        b->zone[i] = z;
    }

    int nod = hv_jr_get(p, t, 0, "nodes");
    if (nod < 0 || t[nod].type != HV_JR_ARR || t[nod].count > HV_NODES_MAX) {
        say(note, nl, "nodes: a list of up to %d", HV_NODES_MAX);
        return false;
    }
    hv_node_cfg_t old_node[HV_NODES_MAX];
    char old_key[HV_NODES_MAX][HV_NODE_KEY_LEN + 1];
    int old_nnodes = w->nnodes > HV_NODES_MAX ? HV_NODES_MAX : w->nnodes;
    memcpy(old_node, w->node, sizeof old_node);
    memcpy(old_key, w->node_key, sizeof old_key);
    w->nnodes = (uint8_t)t[nod].count;
    for (int i = 0; i < w->nnodes; i++) {
        static const char *const keys[] = {"name", "mac", "key", "probes", NULL};
        int o = hv_jr_item(t, nod, i), pr = hv_jr_get(p, t, o, "probes");
        hv_node_cfg_t *n = &w->node[i];
        memset(n, 0, sizeof *n);
        char mac[18];
        if (!hv_jr_keys_only(p, t, o, keys) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, o, "name"), n->name, sizeof n->name) || !n->name[0] || !text_ok(n->name) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, o, "mac"), mac, sizeof mac) || !parse_mac(mac, n->mac) ||
            pr < 0 || t[pr].type != HV_JR_ARR || t[pr].count < 1 ||
            t[pr].count > HV_LINK_PROBES_MAX) {
            say(note, nl, "node %d: name, mac AA:BB:CC:DD:EE:FF, and 1-%d probes", i + 1,
                HV_LINK_PROBES_MAX);
            return false;
        }
        /* The key may be left out for a node already paired (the wiring as
         * the board prints it has no keys); a new node needs one. */
        int kt = hv_jr_get(p, t, o, "key");
        if (kt >= 0) {
            if (!hv_jr_str(p, t, kt, w->node_key[i], sizeof w->node_key[i]) ||
                strlen(w->node_key[i]) != HV_NODE_KEY_LEN || !text_ok(w->node_key[i])) {
                say(note, nl, "node %d: key must be 16 plain characters", i + 1);
                return false;
            }
        } else {
            int j = 0;
            while (j < old_nnodes && memcmp(old_node[j].mac, n->mac, 6) != 0) j++;
            if (j == old_nnodes) {
                say(note, nl, "node %d: a new node needs its 16-character key", i + 1);
                return false;
            }
            memcpy(w->node_key[i], old_key[j], sizeof w->node_key[i]);
        }
        n->enabled = true;
        n->nprobes = (uint8_t)t[pr].count;
        for (int k = 0; k < n->nprobes; k++) {
            int it = hv_jr_item(t, pr, k), si;
            if (t[it].type == HV_JR_NULL) {
                n->sensor[k] = HV_NODE_NO_SENSOR;
            } else if (index_of(p, t, it, b->nsensors, &si)) {
                n->sensor[k] = (uint8_t)si;
            } else {
                say(note, nl, "node %d: probe %d must be a sensor number or null", i + 1, k + 1);
                return false;
            }
        }
    }
    return parse_climate(w, p, t, are, note, nl);
}

/* Smart plugs and grow areas. */
static bool parse_climate(hv_wiring_t *w, const char *p, const hv_jr_tok_t *t, int are, char *note, size_t nl)
{
    int plg = hv_jr_get(p, t, 0, "plugs");
    if (plg >= 0 && (t[plg].type != HV_JR_ARR || t[plg].count > HV_PLUGS_MAX)) {
        say(note, nl, "plugs: a list of up to %d", HV_PLUGS_MAX);
        return false;
    }
    w->nplugs = plg >= 0 ? (uint8_t)t[plg].count : 0;
    for (int i = 0; i < w->nplugs; i++) {
        static const char *const keys[] = {"name", "mac", "switch", NULL};
        int o = hv_jr_item(t, plg, i), st = hv_jr_get(p, t, o, "switch");
        hv_plug_cfg_t *pc = &w->plug[i];
        memset(pc, 0, sizeof *pc);
        char mac[18];
        int32_t sw = 0;
        if (t[o].type != HV_JR_OBJ || !hv_jr_keys_only(p, t, o, keys) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, o, "name"), pc->name, sizeof pc->name) || !pc->name[0] ||
            !text_ok(pc->name) || !hv_jr_str(p, t, hv_jr_get(p, t, o, "mac"), mac, sizeof mac) ||
            !parse_mac(mac, pc->mac) || (st >= 0 && (!hv_jr_int(p, t, st, &sw) || sw < 0 || sw > 3))) {
            say(note, nl, "plug %d: name, mac AA:BB:CC:DD:EE:FF, and optional switch 0-3", i + 1);
            return false;
        }
        pc->sw = (uint8_t)sw;
        for (int j = 0; j < i; j++) {
            if (memcmp(w->plug[j].mac, pc->mac, 6) == 0 && w->plug[j].sw == pc->sw) {
                say(note, nl, "plug %d: the same plug and switch as plug %d", i + 1, j + 1);
                return false;
            }
        }
    }

    hv_climate_cfg_t *cl = &w->clim;
    int old_areas = cl->nareas > HV_AREAS_MAX ? HV_AREAS_MAX : cl->nareas;
    cl->nareas = are >= 0 ? (uint8_t)t[are].count : 0;
    for (int i = 0; i < cl->nareas; i++) {
        static const char *const keys[] = {"name", "air", NULL};
        int o = hv_jr_item(t, are, i);
        hv_area_cfg_t a = i < old_areas ? cl->area[i] : hv_area_new();
        int32_t air;
        if (t[o].type != HV_JR_OBJ || !hv_jr_keys_only(p, t, o, keys) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, o, "name"), a.name, sizeof a.name) || !a.name[0] || !text_ok(a.name) ||
            !hv_jr_int(p, t, hv_jr_get(p, t, o, "air"), &air) || air < 1 || air > HV_AIR_SOURCES) {
            say(note, nl, "area %d: name and air 1-%d", i + 1, HV_AIR_SOURCES);
            return false;
        }
        for (int j = 0; j < i; j++) {
            if (w->area_air[j] == air) {
                say(note, nl, "area %d: air sensor %ld is already area %d's", i + 1, (long)air, j + 1);
                return false;
            }
        }
        w->area_air[i] = (uint8_t)air;
        cl->area[i] = a;
    }

    int olt = hv_jr_get(p, t, 0, "outlets");
    if (olt >= 0 && (t[olt].type != HV_JR_ARR || t[olt].count > HV_OUTLETS_MAX)) {
        say(note, nl, "outlets: a list of up to %d", HV_OUTLETS_MAX);
        return false;
    }
    /* The outlets as they were, to keep the settings of one with the same name. */
    static hv_outlet_cfg_t old[HV_OUTLETS_MAX];
    int nold = cl->noutlets > HV_OUTLETS_MAX ? HV_OUTLETS_MAX : cl->noutlets;
    memcpy(old, cl->outlet, sizeof old);
    cl->noutlets = olt >= 0 ? (uint8_t)t[olt].count : 0;
    bool plug_used[HV_PLUGS_MAX] = {false};
    bool out_used[HV_OUTPUTS_MAX] = {false};
    for (int z = 0; z < w->cfg.nzones; z++) {
        out_used[w->cfg.zone[z].pump_out] = true;
        if (w->cfg.zone[z].valve_out >= 0) out_used[w->cfg.zone[z].valve_out] = true;
    }
    for (int i = 0; i < cl->noutlets; i++) {
        static const char *const keys[] = {"name", "area", "plug", "out", "role", NULL};
        int o = hv_jr_item(t, olt, i), pt = hv_jr_get(p, t, o, "plug"), ot = hv_jr_get(p, t, o, "out");
        int rt = hv_jr_get(p, t, o, "role"), area, idx;
        char name[HV_NAME_LEN], role_s[16] = "other";
        if (t[o].type != HV_JR_OBJ || !hv_jr_keys_only(p, t, o, keys) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, o, "name"), name, sizeof name) || !name[0] || !text_ok(name) ||
            !index_of(p, t, hv_jr_get(p, t, o, "area"), cl->nareas, &area) || (pt >= 0) == (ot >= 0) ||
            (rt >= 0 && !hv_jr_str(p, t, rt, role_s, sizeof role_s))) {
            say(note, nl, "outlet %d: name, area 1-%d, plug or out, and optional role", i + 1, cl->nareas);
            return false;
        }
        int role = -1;
        for (int r = 0; r < HV_ROLES; r++) {
            if (strcmp(role_s, hv_role_name(r)) == 0) role = r;
        }
        if (role < 0) {
            say(note, nl, "outlet %d: role is light, heater, ac, humidifier, dehumidifier, exhaust, fan or other", i + 1);
            return false;
        }
        for (int j = 0; j < i; j++) {
            if (strcmp(cl->outlet[j].name, name) == 0) {
                say(note, nl, "outlet %d: the same name as outlet %d", i + 1, j + 1);
                return false;
            }
        }
        if (pt >= 0) {
            if (!index_of(p, t, pt, w->nplugs, &idx) || plug_used[idx]) {
                say(note, nl, "outlet %d: plug must be one of the %d plugs, not used twice", i + 1, w->nplugs);
                return false;
            }
            plug_used[idx] = true;
            w->outlet_act[i] = (hv_act_t){HV_ACT_PLUG, (uint8_t)idx};
        } else {
            if (!index_of(p, t, ot, HV_OUTPUTS_MAX, &idx) || out_used[idx]) {
                say(note, nl, "outlet %d: out must be a channel 1-%d no zone or outlet uses", i + 1, HV_OUTPUTS_MAX);
                return false;
            }
            out_used[idx] = true;
            w->outlet_act[i] = (hv_act_t){HV_ACT_OUT, (uint8_t)idx};
        }
        hv_outlet_cfg_t oc;
        int same = -1;
        for (int j = 0; j < nold; j++) {
            if (strcmp(old[j].name, name) == 0) same = j;
        }
        if (same >= 0) {
            oc = old[same];      /* role and settings from Home Assistant stay */
        } else {
            memset(&oc, 0, sizeof oc);
            strcpy(oc.name, name);
            hv_outlet_set_role(&oc, (uint8_t)role, cl->area[area].phase);
            oc.mode = HV_MODE_AUTO;   /* runs once its area is switched on */
        }
        oc.area = (uint8_t)area;
        cl->outlet[i] = oc;
    }
    for (int i = cl->noutlets; i < HV_OUTLETS_MAX; i++) w->outlet_act[i] = (hv_act_t){HV_ACT_NONE, 0};
    /* Rules name outlets by place, which a re-wire can change: follow each
     * outlet by name. A rule that drives or reads an outlet no longer
     * wired is removed. */
    int moved[HV_OUTLETS_MAX];
    for (int j = 0; j < HV_OUTLETS_MAX; j++) {
        moved[j] = -1;
        for (int i = 0; j < nold && i < cl->noutlets; i++) {
            if (strcmp(old[j].name, cl->outlet[i].name) == 0) moved[j] = i;
        }
    }
    int kept = 0;
    for (int k = 0; k < cl->nrules && k < HV_RULES_MAX; k++) {
        hv_rule_t r = cl->rule[k];
        int to = r.outlet < HV_OUTLETS_MAX ? moved[r.outlet] : -1;
        bool gone = to < 0;
        r.outlet = (uint8_t)(to < 0 ? 0 : to);
        for (int q = 0; q < r.nconds && q < HV_RULE_CONDS; q++) {
            hv_cond_t *cd = &r.cond[q];
            if (cd->src != HV_SRC_OUTLET_ON && cd->src != HV_SRC_WATTS) continue;
            to = cd->of < HV_OUTLETS_MAX ? moved[cd->of] : -1;
            gone = gone || to < 0;
            cd->of = (uint8_t)(to < 0 ? 0 : to);
        }
        if (!gone) cl->rule[kept++] = r;
    }
    for (int k = kept; k < HV_RULES_MAX; k++) memset(&cl->rule[k], 0, sizeof cl->rule[k]);
    cl->nrules = (uint8_t)kept;
    hv_climate_sanitize(cl);
    return true;
}

bool hv_wiring_apply(hv_wiring_t *w, const char *json, size_t len, char *note, size_t nl)
{
    static hv_jr_tok_t tok[WIRING_TOKENS];
    say(note, nl, "%s", "");
    if (hv_jr_parse(json, len, tok, WIRING_TOKENS) < 1) {
        say(note, nl, "not valid JSON, or too long");
        return false;
    }
    static hv_wiring_t next;
    next = *w;
    if (!parse(&next, json, tok, note, nl)) {
        return false;
    }
    /* The same checks the board runs at every start and when a zone is
     * switched on. Wiring that couldn't work is refused here, at the bench,
     * rather than stored and switched off later. */
    for (int i = 0; i < next.cfg.nzones; i++) {
        hv_board_cfg_t trial = next.cfg;
        for (int j = 0; j < trial.nzones; j++) trial.zone[j].enabled = true;
        hv_cfg_sanitize(&trial);
        if (!trial.zone[i].enabled) {
            say(note, nl, "zone %d: its pump, valve or sensors clash with another zone's", i + 1);
            return false;
        }
    }
    hv_nodes_t nodes;
    hv_wiring_nodes(&next, &nodes);
    hv_nodes_sanitize(&nodes, next.cfg.nsensors);
    for (int i = 0; i < next.nnodes; i++) {
        if (!nodes.cfg[i].enabled) {
            say(note, nl, "node %d: its MAC or a probe's sensor is already used", i + 1);
            return false;
        }
    }
    *w = next;
    return true;
}

void hv_wiring_nodes(const hv_wiring_t *w, hv_nodes_t *n)
{
    memset(n, 0, sizeof *n);
    n->n = w->nnodes;
    for (int i = 0; i < w->nnodes && i < HV_NODES_MAX; i++) {
        n->cfg[i] = w->node[i];
    }
}

typedef struct { char *buf; size_t len, at; bool over; } out_t;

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

int hv_wiring_json(const hv_wiring_t *w, char *buf, size_t len)
{
    out_t o = {.buf = buf, .len = len};
    const hv_board_cfg_t *b = &w->cfg;
    put(&o, "{\"v\":1,\"board\":\"%s\",\"max_pumps_at_once\":%u,\"reservoirs\":[", w->board, b->max_pumps_at_once);
    for (int i = 0; i < b->nreservoirs; i++) put(&o, "%s\"%s\"", i ? "," : "", b->res[i].name);
    put(&o, "],\"sensors\":[");
    for (int k = 0; k < b->nsensors; k++) {
        const hv_sensor_cfg_t *s = &b->sensor[k];
        const char *ty = "capacitive";
        for (size_t i = 0; i < sizeof TYPES / sizeof TYPES[0]; i++) {
            if (TYPES[i].type == s->type) ty = TYPES[i].name;
        }
        put(&o, "%s{\"type\":\"%s\",\"valid\":[%ld,%ld],\"temp_coeff\":%d,\"temp_ref_c10\":%d}", k ? "," : "", ty,
            (long)s->valid_min, (long)s->valid_max, s->temp_coeff, s->temp_ref_c10);
    }
    put(&o, "],\"zones\":[");
    for (int i = 0; i < b->nzones; i++) {
        const hv_zone_cfg_t *z = &b->zone[i];
        put(&o, "%s{\"name\":\"%s\",\"reservoir\":%d,\"pump\":%d,", i ? "," : "", z->name, z->reservoir + 1,
            z->pump_out + 1);
        if (z->valve_out >= 0) put(&o, "\"valve\":%d,", z->valve_out + 1);
        if (w->zone_area[i] >= 0) put(&o, "\"area\":%d,", w->zone_area[i] + 1);
        put(&o, "\"sensors\":[");
        for (int k = 0; k < z->nsensors; k++) put(&o, "%s%d", k ? "," : "", z->sensor[k] + 1);
        put(&o, "]}");
    }
    put(&o, "],\"nodes\":[");
    for (int i = 0; i < w->nnodes; i++) {
        const hv_node_cfg_t *n = &w->node[i];
        put(&o, "%s{\"name\":\"%s\",\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"probes\":[", i ? "," : "", n->name,
            n->mac[0], n->mac[1], n->mac[2], n->mac[3], n->mac[4], n->mac[5]);
        for (int k = 0; k < n->nprobes; k++) {
            if (n->sensor[k] == HV_NODE_NO_SENSOR) put(&o, "%snull", k ? "," : "");
            else put(&o, "%s%d", k ? "," : "", n->sensor[k] + 1);
        }
        put(&o, "]}");
    }
    put(&o, "],\"plugs\":[");
    for (int i = 0; i < w->nplugs; i++) {
        const hv_plug_cfg_t *pc = &w->plug[i];
        put(&o, "%s{\"name\":\"%s\",\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"switch\":%u}", i ? "," : "",
            pc->name, pc->mac[0], pc->mac[1], pc->mac[2], pc->mac[3], pc->mac[4], pc->mac[5], pc->sw);
    }
    put(&o, "],\"areas\":[");
    for (int i = 0; i < w->clim.nareas; i++) {
        put(&o, "%s{\"name\":\"%s\",\"air\":%u}", i ? "," : "", w->clim.area[i].name, w->area_air[i]);
    }
    put(&o, "],\"outlets\":[");
    for (int i = 0; i < w->clim.noutlets; i++) {
        const hv_outlet_cfg_t *oc = &w->clim.outlet[i];
        const hv_act_t *act = &w->outlet_act[i];
        put(&o, "%s{\"name\":\"%s\",\"area\":%d,\"%s\":%d,\"role\":\"%s\"}", i ? "," : "", oc->name, oc->area + 1,
            act->kind == HV_ACT_PLUG ? "plug" : "out", act->idx + 1, hv_role_name(oc->role));
    }
    put(&o, "]}");
    return o.over ? -1 : (int)o.at;
}
