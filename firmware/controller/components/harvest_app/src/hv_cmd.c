#include "hv_cmd.h"

#include <stdio.h>
#include <string.h>

#include "hv_jr.h"
#include "hv_json.h"

#define TOKENS 96   /* a rule_set with three conditions needs about 60 */

static bool id_ok(const char *id)
{
    size_t n = strlen(id);
    if (n < 1 || n > 36) return false;
    for (size_t i = 0; i < n; i++) {
        char ch = id[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || strchr("_.:-", ch))) {
            return false;
        }
    }
    return true;
}

/* A zone number 1..nzones from the command, as an index. */
static bool zone_arg(const char *p, const hv_jr_tok_t *t, int args, const hv_ctrl_t *c, int *zone)
{
    int32_t z;
    if (!hv_jr_int(p, t, hv_jr_get(p, t, args, "zone"), &z) || z < 1 || z > c->cfg.nzones) return false;
    *zone = (int)z - 1;
    return true;
}

/* An outlet number 1..noutlets from the command, as an index. */
static bool outlet_arg(const char *p, const hv_jr_tok_t *t, int args, const hv_climate_t *cl, int *outlet)
{
    int32_t n;
    if (!cl || !hv_jr_int(p, t, hv_jr_get(p, t, args, "outlet"), &n) || n < 1 || n > cl->cfg.noutlets) return false;
    *outlet = (int)n - 1;
    return true;
}

/* An outlet setting's value: role, mode, reading and fan_mode by name
 * ("heater", "auto", "co2", "with_lights"), every other key a number. */
static bool outlet_value(const char *p, const hv_jr_tok_t *t, int tok, const char *key, int32_t *v)
{
    static const char *const fan[HV_FAN_MODES] = {"always", "with_lights", "cycle"};
    const char *names[HV_ROLES];
    int n = 0;
    if (strcmp(key, "role") == 0) {
        for (n = 0; n < HV_ROLES; n++) names[n] = hv_role_name(n);
    } else if (strcmp(key, "mode") == 0) {
        for (n = 0; n < HV_MODES; n++) names[n] = hv_mode_name(n);
    } else if (strcmp(key, "reading") == 0) {
        for (n = 0; n < HV_READS; n++) names[n] = hv_reading_name(n);
    } else if (strcmp(key, "fan_mode") == 0) {
        for (n = 0; n < HV_FAN_MODES; n++) names[n] = fan[n];
    } else {
        return hv_jr_int(p, t, tok, v);
    }
    for (int i = 0; i < n; i++) {
        if (hv_jr_is(p, t, tok, names[i])) {
            *v = i;
            return true;
        }
    }
    return false;
}

/* One condition of a rule_set: {"src":"temp","of":1,"op":"above","value":230,"band":5}. */
static bool cond_arg(const char *p, const hv_jr_tok_t *t, int o, hv_cond_t *q)
{
    static const char *const k[] = {"src", "of", "op", "value", "band", NULL};
    int st = hv_jr_get(p, t, o, "src"), ot = hv_jr_get(p, t, o, "op"), bt = hv_jr_get(p, t, o, "band");
    int32_t of, band = 0;
    if (o < 0 || t[o].type != HV_JR_OBJ || !hv_jr_keys_only(p, t, o, k) ||
        !hv_jr_int(p, t, hv_jr_get(p, t, o, "of"), &of) || of < 1 || of > 255 ||
        !hv_jr_int(p, t, hv_jr_get(p, t, o, "value"), &q->value) || (bt >= 0 && !hv_jr_int(p, t, bt, &band))) {
        return false;
    }
    int src = -1, op = -1;
    for (int i = 0; i < HV_SRCS; i++) {
        if (hv_jr_is(p, t, st, hv_src_name(i))) src = i;
    }
    for (int i = 0; i < HV_OPS; i++) {
        if (hv_jr_is(p, t, ot, hv_op_name(i))) op = i;
    }
    if (src < 0 || op < 0) return false;
    q->src = (uint8_t)src;
    q->of = (uint8_t)(of - 1);
    q->op = (uint8_t)op;
    q->band = band;
    return true;
}

/* An area number 1..nareas from the command, as an index. */
static bool area_arg(const char *p, const hv_jr_tok_t *t, int args, const hv_climate_t *cl, int *area)
{
    int32_t a;
    if (!cl || !hv_jr_int(p, t, hv_jr_get(p, t, args, "area"), &a) || a < 1 || a > cl->cfg.nareas) return false;
    *area = (int)a - 1;
    return true;
}

static hv_reason_t run(hv_ctrl_t *c, hv_climate_t *cl, const hv_snapshot_t *s, const char *p, const hv_jr_tok_t *t,
                       int root, hv_cmd_result_t *res)
{
    int cmd = hv_jr_get(p, t, root, "cmd");
    int args = hv_jr_get(p, t, root, "args");
    int32_t v;
    if (!hv_jr_int(p, t, hv_jr_get(p, t, root, "v"), &v) || v != 1) return HV_R_BAD_ARGS;
    static const char *const top[] = {"v", "id", "cmd", "args", NULL};
    if (!hv_jr_keys_only(p, t, root, top)) return HV_R_BAD_ARGS;

    static const char *const known[] = {"water_now", "set", "set_name", "calibrate", "clear_lock", "stop", "resume",
                                        "area_set", "area_name", "area_preset", "outlet_set",
                                        "outlet_name", "rule_set", "rule_clear", NULL};
    bool is_known = false;
    for (const char *const *k = known; *k && !is_known; k++) {
        is_known = hv_jr_is(p, t, cmd, *k);
    }
    if (!is_known) return HV_R_UNKNOWN_CMD;

    if (hv_jr_is(p, t, cmd, "stop") || hv_jr_is(p, t, cmd, "resume")) {
        if (args >= 0) return HV_R_BAD_ARGS;
        res->state_changed = true;
        return hv_jr_is(p, t, cmd, "stop") ? hv_cmd_stop(c, s) : hv_cmd_resume(c);
    }
    if (args < 0 || t[args].type != HV_JR_OBJ) return HV_R_BAD_ARGS;
    int zone;
    if (hv_jr_is(p, t, cmd, "water_now")) {
        static const char *const k[] = {"zone", "s", NULL};
        int32_t secs;
        if (!hv_jr_keys_only(p, t, args, k) || !zone_arg(p, t, args, c, &zone) ||
            !hv_jr_int(p, t, hv_jr_get(p, t, args, "s"), &secs)) {
            return HV_R_BAD_ARGS;
        }
        return hv_cmd_water_now(c, s, zone, secs);
    }
    if (hv_jr_is(p, t, cmd, "set")) {
        static const char *const k[] = {"zone", "key", "value", NULL};
        char key[24];
        int32_t val;
        if (!hv_jr_keys_only(p, t, args, k) || !zone_arg(p, t, args, c, &zone) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, args, "key"), key, sizeof key) ||
            !hv_jr_int(p, t, hv_jr_get(p, t, args, "value"), &val)) {
            return HV_R_BAD_ARGS;
        }
        hv_reason_t r = hv_cmd_set(c, zone, key, val);
        res->cfg_changed = r == HV_OK;
        return r;
    }
    if (hv_jr_is(p, t, cmd, "set_name")) {
        static const char *const k[] = {"zone", "name", NULL};
        char name[HV_NAME_LEN];
        if (!hv_jr_keys_only(p, t, args, k) || !zone_arg(p, t, args, c, &zone) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, args, "name"), name, sizeof name) || !name[0]) {
            return HV_R_BAD_ARGS;
        }
        hv_reason_t r = hv_cmd_set_name(c, zone, name);
        res->cfg_changed = r == HV_OK;
        return r;
    }
    if (hv_jr_is(p, t, cmd, "calibrate")) {
        static const char *const k[] = {"sensor", "cal_dry", "cal_wet", NULL};
        int32_t sensor, dry, wet;
        if (!hv_jr_keys_only(p, t, args, k) || !hv_jr_int(p, t, hv_jr_get(p, t, args, "sensor"), &sensor) ||
            sensor < 1 || sensor > c->cfg.nsensors || !hv_jr_int(p, t, hv_jr_get(p, t, args, "cal_dry"), &dry) ||
            !hv_jr_int(p, t, hv_jr_get(p, t, args, "cal_wet"), &wet)) {
            return HV_R_BAD_ARGS;
        }
        hv_reason_t r = hv_cmd_set_cal(c, (int)sensor - 1, dry, wet);
        res->cfg_changed = r == HV_OK;
        return r;
    }
    int area;
    if (hv_jr_is(p, t, cmd, "area_set")) {
        static const char *const k[] = {"area", "key", "value", NULL};
        char key[24];
        int32_t val;
        if (!hv_jr_keys_only(p, t, args, k) || !area_arg(p, t, args, cl, &area) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, args, "key"), key, sizeof key) ||
            !hv_jr_int(p, t, hv_jr_get(p, t, args, "value"), &val)) {
            return HV_R_BAD_ARGS;
        }
        hv_reason_t r = hv_area_set(cl, area, key, val);
        res->clim_changed = r == HV_OK;
        return r;
    }
    if (hv_jr_is(p, t, cmd, "area_name")) {
        static const char *const k[] = {"area", "name", NULL};
        char name[HV_NAME_LEN];
        if (!hv_jr_keys_only(p, t, args, k) || !area_arg(p, t, args, cl, &area) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, args, "name"), name, sizeof name)) {
            return HV_R_BAD_ARGS;
        }
        hv_reason_t r = hv_area_set_name(cl, area, name);
        res->clim_changed = r == HV_OK;
        return r;
    }
    if (hv_jr_is(p, t, cmd, "area_preset")) {
        static const char *const k[] = {"area", "phase", NULL};
        static const char *const phases[] = {"veg", "flower", "clone", "dry", "other"};
        if (!hv_jr_keys_only(p, t, args, k) || !area_arg(p, t, args, cl, &area)) return HV_R_BAD_ARGS;
        int ph = hv_jr_get(p, t, args, "phase"), phase = -1;
        for (int i = 0; i < 5; i++) {
            if (hv_jr_is(p, t, ph, phases[i])) phase = i;
        }
        hv_reason_t r = hv_area_load_preset(cl, area, phase);
        res->clim_changed = r == HV_OK;
        return r;
    }
    int outlet;
    if (hv_jr_is(p, t, cmd, "outlet_set")) {
        static const char *const k[] = {"outlet", "key", "value", NULL};
        char key[24];
        int32_t val;
        if (!hv_jr_keys_only(p, t, args, k) || !outlet_arg(p, t, args, cl, &outlet) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, args, "key"), key, sizeof key) ||
            !outlet_value(p, t, hv_jr_get(p, t, args, "value"), key, &val)) {
            return HV_R_BAD_ARGS;
        }
        hv_reason_t r = hv_outlet_set(cl, outlet, key, val);
        res->clim_changed = r == HV_OK;
        return r;
    }
    if (hv_jr_is(p, t, cmd, "outlet_name")) {
        static const char *const k[] = {"outlet", "name", NULL};
        char name[HV_NAME_LEN];
        if (!hv_jr_keys_only(p, t, args, k) || !outlet_arg(p, t, args, cl, &outlet) ||
            !hv_jr_str(p, t, hv_jr_get(p, t, args, "name"), name, sizeof name)) {
            return HV_R_BAD_ARGS;
        }
        hv_reason_t r = hv_outlet_set_name(cl, outlet, name);
        res->clim_changed = r == HV_OK;
        return r;
    }
    int32_t n;
    if (hv_jr_is(p, t, cmd, "rule_set")) {
        static const char *const k[] = {"rule", "on", "outlet", "action", "when", "hold_s", NULL};
        int wt = hv_jr_get(p, t, args, "when"), at = hv_jr_get(p, t, args, "action"), ont = hv_jr_get(p, t, args, "on");
        int ht = hv_jr_get(p, t, args, "hold_s");
        int32_t out, hold = 0;
        hv_rule_t r;
        memset(&r, 0, sizeof r);
        r.on = true;
        if (!cl || !hv_jr_keys_only(p, t, args, k) || !hv_jr_int(p, t, hv_jr_get(p, t, args, "rule"), &n) ||
            !hv_jr_int(p, t, hv_jr_get(p, t, args, "outlet"), &out) || out < 1 || out > 255 ||
            (ont >= 0 && !hv_jr_bool(t, ont, &r.on)) || (ht >= 0 && !hv_jr_int(p, t, ht, &hold)) ||
            hold < 0 || hold > 65535 || wt < 0 || t[wt].type != HV_JR_ARR || t[wt].count < 1 ||
            t[wt].count > HV_RULE_CONDS) {
            return HV_R_BAD_ARGS;
        }
        if (hv_jr_is(p, t, at, "on")) r.action = HV_ACT_RULE_ON;
        else if (hv_jr_is(p, t, at, "off")) r.action = HV_ACT_RULE_OFF;
        else return HV_R_BAD_ARGS;
        r.outlet = (uint8_t)(out - 1);
        r.hold_s = (uint16_t)hold;
        r.nconds = (uint8_t)t[wt].count;
        for (int q = 0; q < r.nconds; q++) {
            if (!cond_arg(p, t, hv_jr_item(t, wt, q), &r.cond[q])) return HV_R_BAD_ARGS;
        }
        hv_reason_t rr = n < 1 ? HV_R_BAD_ARGS : hv_rule_set(cl, (int)n - 1, &r);
        res->clim_changed = rr == HV_OK;
        return rr;
    }
    if (hv_jr_is(p, t, cmd, "rule_clear")) {
        static const char *const k[] = {"rule", NULL};
        if (!cl || !hv_jr_keys_only(p, t, args, k) || !hv_jr_int(p, t, hv_jr_get(p, t, args, "rule"), &n) || n < 1) {
            return HV_R_BAD_ARGS;
        }
        hv_reason_t rr = hv_rule_clear(cl, (int)n - 1);
        res->clim_changed = rr == HV_OK;
        return rr;
    }
    if (hv_jr_is(p, t, cmd, "clear_lock")) {
        static const char *const k[] = {"zone", NULL};
        if (!hv_jr_keys_only(p, t, args, k)) return HV_R_BAD_ARGS;
        if (hv_jr_is(p, t, hv_jr_get(p, t, args, "zone"), "all")) {
            zone = -1;
        } else if (!zone_arg(p, t, args, c, &zone)) {
            return HV_R_BAD_ARGS;
        }
        res->state_changed = true;
        return hv_cmd_clear_lock(c, s, zone);
    }
    return HV_R_UNKNOWN_CMD;   /* not reached: every known command is handled above */
}

hv_cmd_result_t hv_cmd_handle(hv_ctrl_t *c, hv_climate_t *clim, const hv_snapshot_t *s, const char *payload,
                              size_t len, char *reply, size_t reply_len)
{
    hv_cmd_result_t res = {0};
    hv_jr_tok_t t[TOKENS];
    char id[40];
    int n = hv_jr_parse(payload, len, t, TOKENS);
    if (n < 1 || t[0].type != HV_JR_OBJ || !hv_jr_str(payload, t, hv_jr_get(payload, t, 0, "id"), id, sizeof id) ||
        !id_ok(id)) {
        return res;   /* no id to answer to: dropped, counted by the caller */
    }
    res.reason = run(c, clim, s, payload, t, 0, &res);
    res.reply = hv_reply_json(id, res.reason, reply, reply_len) > 0;
    return res;
}

int hv_boot_json(const char *reason, const char *fw, char *buf, size_t len)
{
    static const char *const ok[] = {"power_on", "software", "panic", "watchdog", "brownout", "other", NULL};
    bool known = false;
    for (const char *const *r = ok; *r && !known; r++) known = strcmp(*r, reason) == 0;
    int n = known ? snprintf(buf, len, "{\"v\":1,\"ev\":\"boot\",\"reason\":\"%s\",\"fw\":\"%s\"}", reason, fw) : -1;
    return n < 0 || (size_t)n >= len ? -1 : n;
}
