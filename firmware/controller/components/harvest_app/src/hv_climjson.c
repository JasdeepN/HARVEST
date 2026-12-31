#include "hv_climjson.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>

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

/* Names are checked plain ASCII by the wiring and the commands; this keeps
 * the JSON valid whatever comes from flash. */
static void put_name(out_t *o, const char *s)
{
    put(o, "\"");
    for (const char *p = s; *p && p - s < HV_NAME_LEN; p++) {
        put(o, "%c", (*p >= 0x20 && *p < 0x7f && *p != '"' && *p != '\\') ? *p : '_');
    }
    put(o, "\"");
}

static void put_f(out_t *o, float v, int decimals)
{
    if (isnan(v)) put(o, "null");
    else put(o, "%.*f", decimals, (double)v);
}

static const char *const ALARM_NAMES[] = {"no_power", "over_power", "on_too_long"};

int hv_climate_json(const hv_climate_t *c, const hv_wiring_t *w, const hv_plug_rt_t *plugs, const hv_clim_snap_t *s,
                    char *buf, size_t len)
{
    out_t o = {.buf = buf, .len = len};
    put(&o, "{\"v\":1,\"board\":");
    put_name(&o, w->board);
    put(&o, ",\"clock\":%s,\"areas\":[", s->minute >= 0 ? "true" : "false");
    for (int i = 0; i < c->cfg.nareas && i < HV_AREAS_MAX; i++) {
        const hv_area_cfg_t *a = &c->cfg.area[i];
        const hv_area_rt_t *rt = &c->area_rt[i];
        const hv_air_reading_t *air = &s->air[i];
        put(&o, "%s{\"n\":%d,\"name\":", i ? "," : "", i + 1);
        put_name(&o, a->name);
        put(&o, ",\"phase\":\"%s\",\"on\":%s,\"air\":{", hv_phase_name(a->phase), a->enabled ? "true" : "false");
        if (air->ok) {
            put(&o, "\"temp_c\":%.1f,\"rh_pct\":%.1f,\"co2_ppm\":", air->temp_c10 / 10.0, air->rh_x10 / 10.0);
            if (air->co2_x10 >= 0) put(&o, "%ld", (long)lround(air->co2_x10 / 10.0));
            else put(&o, "null");
            put(&o, ",\"age_s\":%lu", (unsigned long)air->age_s);
        } else {
            put(&o, "\"temp_c\":null,\"rh_pct\":null,\"co2_ppm\":null,\"age_s\":null");
        }
        put(&o, ",\"sensor\":%u,\"ok\":%s,\"vpd_kpa\":", w->area_air[i], rt->air_ok ? "true" : "false");
        if (rt->vpd_ok) put(&o, "%.2f", rt->vpd_x100 / 100.0);
        else put(&o, "null");
        if (rt->rate_ok) put(&o, ",\"temp_c_per_min\":%.1f,\"rh_pct_per_min\":%.1f}", rt->temp_rate / 10.0, rt->rh_rate / 10.0);
        else put(&o, ",\"temp_c_per_min\":null,\"rh_pct_per_min\":null}");
        put(&o, ",\"day\":%s,\"heat_cut\":%s,\"settling\":%s,\"vpd_rh_target_pct\":", rt->day ? "true" : "false",
            rt->heat_cut ? "true" : "false", rt->settling ? "true" : "false");
        if (rt->rh_target_x10 >= 0) put(&o, "%.1f", rt->rh_target_x10 / 10.0);
        else put(&o, "null");
        put(&o, ",\"set\":{\"light_on_min\":%u,\"light_min\":%u,\"max_temp_c10\":%d,\"lights_cut_c10\":%d,"
                "\"max_rh\":%u,\"vpd_on\":%u,\"vpd_day_x100\":%u,\"vpd_night_x100\":%u,\"leaf_offset_c10\":%u,"
                "\"settle_temp_c10\":%u,\"settle_rh_x10\":%u,\"settle_s\":%u}}",
            a->light_on_min, a->light_min, a->max_temp_c10, a->lights_cut_c10, a->max_rh, a->vpd_on ? 1u : 0u,
            a->vpd_day_x100, a->vpd_night_x100, a->leaf_offset_c10, a->settle_temp_c10, a->settle_rh_x10, a->settle_s);
    }
    put(&o, "],\"outlets\":[");
    for (int i = 0; i < c->cfg.noutlets && i < HV_OUTLETS_MAX; i++) {
        const hv_outlet_cfg_t *oc = &c->cfg.outlet[i];
        const hv_outlet_rt_t *rt = &c->rt[i];
        const hv_act_t *act = &w->outlet_act[i];
        const hv_plug_rt_t *p = act->kind == HV_ACT_PLUG && act->idx < HV_PLUGS_MAX ? &plugs[act->idx] : NULL;
        float watts = p && p->reported ? p->watts : NAN;
        put(&o, "%s{\"n\":%d,\"name\":", i ? "," : "", i + 1);
        put_name(&o, oc->name);
        put(&o, ",\"area\":%u,\"role\":\"%s\",\"mode\":\"%s\",\"on\":%s,\"why\":\"%s\",\"for_s\":%lu,\"alarms\":[",
            oc->area + 1, hv_role_name(oc->role), hv_mode_name(oc->mode), rt->on ? "true" : "false",
            hv_why_name(rt->why), (unsigned long)(s->now_s - rt->since_s));
        uint8_t bits = hv_outlet_alarms(c, i, watts, s->now_s);
        bool first = true;
        for (int b = 0; b < 3; b++) {
            if (!(bits & (1u << b))) continue;
            put(&o, "%s\"%s\"", first ? "" : ",", ALARM_NAMES[b]);
            first = false;
        }
        put(&o, "],\"rule\":");
        if (rt->rule >= 0) put(&o, "%d,", rt->rule + 1);
        else put(&o, "null,");
        if (p) {
            put(&o, "\"plug\":%d,\"reachable\":%s,\"plug_on\":", act->idx + 1, hv_plug_reachable(p) ? "true" : "false");
            if (p->reported) put(&o, "%s", p->output ? "true" : "false");
            else put(&o, "null");
            put(&o, ",\"watts\":");
            put_f(&o, watts, 1);
        } else {
            put(&o, "\"out\":%d", act->idx + 1);
        }
        put(&o, ",\"set\":{\"reading\":\"%s\",\"day_set\":%ld,\"night_set\":%ld,\"band\":%ld,\"fan_mode\":%u,"
                "\"fan_on_min\":%u,\"fan_off_min\":%u,\"fresh_air_min\":%u,\"watts_min\":%u,\"watts_max\":%u,"
                "\"max_on_min\":%u}}",
            hv_reading_name(oc->reading), (long)oc->day_set, (long)oc->night_set, (long)oc->band, oc->fan_mode,
            oc->fan_on_min, oc->fan_off_min, oc->fresh_air_min, oc->watts_min, oc->watts_max, oc->max_on_min);
    }
    put(&o, "],\"rules\":[");
    for (int k = 0; k < c->cfg.nrules && k < HV_RULES_MAX; k++) {
        const hv_rule_t *r = &c->cfg.rule[k];
        put(&o, "%s{\"n\":%d,\"on\":%s,\"outlet\":%u,\"action\":\"%s\",\"hold_s\":%u,\"applies\":%s,\"when\":[",
            k ? "," : "", k + 1, r->on ? "true" : "false", r->outlet + 1, r->action == HV_ACT_RULE_ON ? "on" : "off",
            r->hold_s, c->rule_rt[k].applies ? "true" : "false");
        for (int q = 0; q < r->nconds && q < HV_RULE_CONDS; q++) {
            const hv_cond_t *cd = &r->cond[q];
            put(&o, "%s{\"src\":\"%s\",\"of\":%u,\"op\":\"%s\",\"value\":%ld,\"band\":%ld,\"holds\":%s}", q ? "," : "",
                hv_src_name(cd->src), cd->of + 1, hv_op_name(cd->op), (long)cd->value, (long)cd->band,
                c->rule_rt[k].cond[q] ? "true" : "false");
        }
        put(&o, "]}");
    }
    put(&o, "]}");
    return o.over ? -1 : (int)o.at;
}
