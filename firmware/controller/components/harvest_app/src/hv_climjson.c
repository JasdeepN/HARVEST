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

int hv_climate_json(const hv_climate_t *c, const hv_wiring_t *w, const hv_plug_rt_t *plugs, const hv_clim_snap_t *s,
                    const float *co2_ppm, char *buf, size_t len)
{
    out_t o = {.buf = buf, .len = len};
    put(&o, "{\"v\":1,\"board\":");
    put_name(&o, w->board);
    put(&o, ",\"clock\":%s,\"areas\":[", s->minute >= 0 ? "true" : "false");
    for (int i = 0; i < c->cfg.nareas && i < HV_AREAS_MAX; i++) {
        const hv_area_cfg_t *a = &c->cfg.area[i];
        const hv_area_rt_t *rt = &c->rt[i];
        const hv_air_reading_t *air = &s->air[i];
        put(&o, "%s{\"n\":%d,\"name\":", i ? "," : "", i + 1);
        put_name(&o, a->name);
        put(&o, ",\"phase\":\"%s\",\"on\":%s,\"air\":{", hv_phase_name(a->phase), a->enabled ? "true" : "false");
        if (air->ok) {
            put(&o, "\"temp_c\":%.1f,\"rh_pct\":%.1f,\"co2_ppm\":", air->temp_c10 / 10.0, air->rh_x10 / 10.0);
            put_f(&o, co2_ppm ? co2_ppm[i] : NAN, 0);
            put(&o, ",\"age_s\":%lu", (unsigned long)air->age_s);
        } else {
            put(&o, "\"temp_c\":null,\"rh_pct\":null,\"co2_ppm\":null,\"age_s\":null");
        }
        put(&o, ",\"sensor\":%u,\"ok\":%s},", w->area_air[i], rt->air_ok ? "true" : "false");
        put(&o, "\"day\":%s,\"heat_cut\":%s,\"target\":{\"temp_c\":%.1f,\"rh_pct\":%u},\"devices\":[",
            rt->day ? "true" : "false", rt->heat_cut ? "true" : "false", rt->target_temp_c10 / 10.0, rt->target_rh);
        bool first = true;
        for (int d = 0; d < HV_DEVS; d++) {
            const hv_act_t *act = &w->area_dev[i][d];
            if (act->kind == HV_ACT_NONE) continue;
            put(&o, "%s{\"dev\":\"%s\",\"on\":%s,\"why\":\"%s\",", first ? "" : ",", hv_dev_name(d),
                rt->dev[d].on ? "true" : "false", hv_why_name(rt->dev[d].why));
            first = false;
            if (act->kind == HV_ACT_OUT) {
                put(&o, "\"out\":%d}", act->idx + 1);
                continue;
            }
            const hv_plug_rt_t *p = &plugs[act->idx];
            put(&o, "\"plug\":%d,\"reachable\":%s,\"plug_on\":", act->idx + 1, hv_plug_reachable(p) ? "true" : "false");
            if (p->reported) put(&o, "%s", p->output ? "true" : "false");
            else put(&o, "null");
            put(&o, ",\"watts\":");
            put_f(&o, p->reported ? p->watts : NAN, 1);
            put(&o, "}");
        }
        put(&o, "],\"set\":{\"light_on_min\":%u,\"light_min\":%u,\"day_temp_c10\":%d,\"night_temp_c10\":%d,"
                "\"temp_band_c10\":%d,\"day_rh\":%u,\"night_rh\":%u,\"rh_band\":%u,\"max_temp_c10\":%d,"
                "\"lights_cut_c10\":%d,\"max_rh\":%u,\"fan_mode\":%u,\"fan_on_min\":%u,\"fan_off_min\":%u,"
                "\"exhaust_min_hour\":%u}}",
            a->light_on_min, a->light_min, a->day_temp_c10, a->night_temp_c10, a->temp_band_c10, a->day_rh, a->night_rh,
            a->rh_band, a->max_temp_c10, a->lights_cut_c10, a->max_rh, a->fan_mode, a->fan_on_min, a->fan_off_min,
            a->exhaust_min_hour);
    }
    put(&o, "]}");
    return o.over ? -1 : (int)o.at;
}
