#include "hv_climate.h"

#include <string.h>

static const char *const DEV_NAMES[HV_DEVS] = {"light", "heater", "ac", "humidifier", "dehumidifier", "exhaust", "fan"};
static const char *const WHY_NAMES[HV_WHYS] = {"not_fitted", "area_off", "target",  "schedule", "fresh_air",
                                               "too_hot",    "too_humid", "no_air", "no_clock", "stopped",
                                               "leak",       "interlock", "min_time"};
static const char *const PHASE_NAMES[HV_PHASES] = {"veg", "flower", "clone", "dry", "other"};

const char *hv_dev_name(int dev) { return dev >= 0 && dev < HV_DEVS ? DEV_NAMES[dev] : "?"; }
const char *hv_why_name(int why) { return why >= 0 && why < HV_WHYS ? WHY_NAMES[why] : "?"; }
const char *hv_phase_name(int phase) { return phase >= 0 && phase < HV_PHASES ? PHASE_NAMES[phase] : "other"; }

int hv_dev_from_name(const char *name)
{
    for (int d = 0; d < HV_DEVS; d++) {
        if (strcmp(DEV_NAMES[d], name) == 0) return d;
    }
    return -1;
}

/* ---- settings ---- */

void hv_area_preset(hv_area_cfg_t *a, uint8_t phase)
{
    if (phase >= HV_PHASES) phase = HV_PHASE_OTHER;
    a->phase = phase;
    a->temp_band_c10 = 10;
    a->rh_band = 5;
    a->fan_mode = HV_FAN_ALWAYS;
    a->fan_on_min = 15;
    a->fan_off_min = 15;
    switch (phase) {
    case HV_PHASE_FLOWER:
        a->light_on_min = 8 * 60;
        a->light_min = 12 * 60;
        a->day_temp_c10 = 240;
        a->night_temp_c10 = 200;
        a->day_rh = 50;
        a->night_rh = 45;
        a->max_temp_c10 = 290;
        a->lights_cut_c10 = 320;
        a->max_rh = 65;
        a->exhaust_min_hour = 15;
        break;
    case HV_PHASE_CLONE:
        a->light_on_min = 6 * 60;
        a->light_min = 18 * 60;
        a->day_temp_c10 = 240;
        a->night_temp_c10 = 220;
        a->day_rh = 75;
        a->night_rh = 75;
        a->max_temp_c10 = 290;
        a->lights_cut_c10 = 320;
        a->max_rh = 90;
        a->exhaust_min_hour = 5;
        break;
    case HV_PHASE_DRY:
        a->light_on_min = 0;
        a->light_min = 0;
        a->day_temp_c10 = 180;
        a->night_temp_c10 = 180;
        a->temp_band_c10 = 10;
        a->day_rh = 60;
        a->night_rh = 60;
        a->rh_band = 3;
        a->max_temp_c10 = 240;
        a->lights_cut_c10 = 260;
        a->max_rh = 70;
        a->exhaust_min_hour = 5;
        break;
    default:   /* veg and other */
        a->light_on_min = 6 * 60;
        a->light_min = 18 * 60;
        a->day_temp_c10 = 250;
        a->night_temp_c10 = 210;
        a->day_rh = 65;
        a->night_rh = 60;
        a->max_temp_c10 = 300;
        a->lights_cut_c10 = 330;
        a->max_rh = 80;
        a->exhaust_min_hour = 10;
        break;
    }
}

hv_area_cfg_t hv_area_new(void)
{
    hv_area_cfg_t a;
    memset(&a, 0, sizeof a);
    a.enabled = false;
    hv_area_preset(&a, HV_PHASE_VEG);
    return a;
}

static bool in_range(int32_t v, int32_t lo, int32_t hi) { return v >= lo && v <= hi; }

/* Each setting on its own, against the hard limits. */
static bool settings_in_limits(const hv_area_cfg_t *a)
{
    return a->phase < HV_PHASES && a->light_on_min < 1440 && a->light_min <= 1440 &&
           in_range(a->day_temp_c10, HV_TEMP_SET_MIN_C10, HV_TEMP_SET_MAX_C10) &&
           in_range(a->night_temp_c10, HV_TEMP_SET_MIN_C10, HV_TEMP_SET_MAX_C10) &&
           in_range(a->temp_band_c10, HV_TEMP_BAND_MIN_C10, HV_TEMP_BAND_MAX_C10) &&
           in_range(a->day_rh, HV_RH_SET_MIN, HV_RH_SET_MAX) && in_range(a->night_rh, HV_RH_SET_MIN, HV_RH_SET_MAX) &&
           in_range(a->rh_band, HV_RH_BAND_MIN, HV_RH_BAND_MAX) &&
           in_range(a->max_temp_c10, HV_MAX_TEMP_MIN_C10, HV_MAX_TEMP_MAX_C10) &&
           in_range(a->lights_cut_c10, HV_MAX_TEMP_MIN_C10, HV_LIGHTS_CUT_MAX_C10) &&
           in_range(a->max_rh, HV_MAX_RH_MIN, HV_MAX_RH_MAX) && a->fan_mode < HV_FAN_MODES &&
           in_range(a->fan_on_min, 1, 60) && in_range(a->fan_off_min, 0, 60) && a->exhaust_min_hour <= 60;
}

/* The settings together: no target the area would cool or dry away from as
 * soon as it reached it. */
static bool settings_agree(const hv_area_cfg_t *a)
{
    return a->day_temp_c10 + a->temp_band_c10 < a->max_temp_c10 &&
           a->night_temp_c10 + a->temp_band_c10 < a->max_temp_c10 && a->lights_cut_c10 >= a->max_temp_c10 &&
           a->day_rh + a->rh_band < a->max_rh && a->night_rh + a->rh_band < a->max_rh;
}

static int16_t clamp16(int32_t v, int32_t lo, int32_t hi) { return (int16_t)(v < lo ? lo : v > hi ? hi : v); }
static uint8_t clamp8(int32_t v, int32_t lo, int32_t hi) { return (uint8_t)(v < lo ? lo : v > hi ? hi : v); }

bool hv_climate_sanitize(hv_climate_cfg_t *cfg)
{
    hv_climate_cfg_t before = *cfg;
    if (cfg->nareas > HV_AREAS_MAX) cfg->nareas = HV_AREAS_MAX;
    for (int i = 0; i < cfg->nareas; i++) {
        hv_area_cfg_t *a = &cfg->area[i];
        a->name[HV_NAME_LEN - 1] = '\0';
        a->fitted &= (1u << HV_DEVS) - 1;
        if (a->phase >= HV_PHASES) a->phase = HV_PHASE_OTHER;
        if (a->light_on_min >= 1440) a->light_on_min = 0;
        if (a->light_min > 1440) a->light_min = 1440;
        a->day_temp_c10 = clamp16(a->day_temp_c10, HV_TEMP_SET_MIN_C10, HV_TEMP_SET_MAX_C10);
        a->night_temp_c10 = clamp16(a->night_temp_c10, HV_TEMP_SET_MIN_C10, HV_TEMP_SET_MAX_C10);
        a->temp_band_c10 = clamp16(a->temp_band_c10, HV_TEMP_BAND_MIN_C10, HV_TEMP_BAND_MAX_C10);
        a->day_rh = clamp8(a->day_rh, HV_RH_SET_MIN, HV_RH_SET_MAX);
        a->night_rh = clamp8(a->night_rh, HV_RH_SET_MIN, HV_RH_SET_MAX);
        a->rh_band = clamp8(a->rh_band, HV_RH_BAND_MIN, HV_RH_BAND_MAX);
        a->max_temp_c10 = clamp16(a->max_temp_c10, HV_MAX_TEMP_MIN_C10, HV_MAX_TEMP_MAX_C10);
        a->lights_cut_c10 = clamp16(a->lights_cut_c10, HV_MAX_TEMP_MIN_C10, HV_LIGHTS_CUT_MAX_C10);
        a->max_rh = clamp8(a->max_rh, HV_MAX_RH_MIN, HV_MAX_RH_MAX);
        if (a->fan_mode >= HV_FAN_MODES) a->fan_mode = HV_FAN_ALWAYS;
        a->fan_on_min = clamp8(a->fan_on_min, 1, 60);
        a->fan_off_min = clamp8(a->fan_off_min, 0, 60);
        a->exhaust_min_hour = clamp8(a->exhaust_min_hour, 0, 60);
        if (!settings_agree(a)) a->enabled = false;
    }
    return memcmp(&before, cfg, sizeof before) != 0;
}

typedef struct { const char *key; int32_t lo, hi; } key_t_;

static const key_t_ KEYS[] = {
    {"on", 0, 1},
    {"phase", 0, HV_PHASES - 1},
    {"light_on_min", 0, 1439},
    {"light_min", 0, 1440},
    {"day_temp_c10", HV_TEMP_SET_MIN_C10, HV_TEMP_SET_MAX_C10},
    {"night_temp_c10", HV_TEMP_SET_MIN_C10, HV_TEMP_SET_MAX_C10},
    {"temp_band_c10", HV_TEMP_BAND_MIN_C10, HV_TEMP_BAND_MAX_C10},
    {"day_rh", HV_RH_SET_MIN, HV_RH_SET_MAX},
    {"night_rh", HV_RH_SET_MIN, HV_RH_SET_MAX},
    {"rh_band", HV_RH_BAND_MIN, HV_RH_BAND_MAX},
    {"max_temp_c10", HV_MAX_TEMP_MIN_C10, HV_MAX_TEMP_MAX_C10},
    {"lights_cut_c10", HV_MAX_TEMP_MIN_C10, HV_LIGHTS_CUT_MAX_C10},
    {"max_rh", HV_MAX_RH_MIN, HV_MAX_RH_MAX},
    {"fan_mode", 0, HV_FAN_MODES - 1},
    {"fan_on_min", 1, 60},
    {"fan_off_min", 0, 60},
    {"exhaust_min_hour", 0, 60},
};

static void put_key(hv_area_cfg_t *a, int k, int32_t v)
{
    switch (k) {
    case 0: a->enabled = v != 0; break;
    case 1: a->phase = (uint8_t)v; break;
    case 2: a->light_on_min = (uint16_t)v; break;
    case 3: a->light_min = (uint16_t)v; break;
    case 4: a->day_temp_c10 = (int16_t)v; break;
    case 5: a->night_temp_c10 = (int16_t)v; break;
    case 6: a->temp_band_c10 = (int16_t)v; break;
    case 7: a->day_rh = (uint8_t)v; break;
    case 8: a->night_rh = (uint8_t)v; break;
    case 9: a->rh_band = (uint8_t)v; break;
    case 10: a->max_temp_c10 = (int16_t)v; break;
    case 11: a->lights_cut_c10 = (int16_t)v; break;
    case 12: a->max_rh = (uint8_t)v; break;
    case 13: a->fan_mode = (uint8_t)v; break;
    case 14: a->fan_on_min = (uint8_t)v; break;
    case 15: a->fan_off_min = (uint8_t)v; break;
    case 16: a->exhaust_min_hour = (uint8_t)v; break;
    default: break;
    }
}

hv_reason_t hv_area_set(hv_climate_t *c, int area, const char *key, int32_t v)
{
    if (area < 0 || area >= c->cfg.nareas) return HV_R_BAD_ARGS;
    int k = -1;
    for (int i = 0; i < (int)(sizeof KEYS / sizeof KEYS[0]); i++) {
        if (strcmp(KEYS[i].key, key) == 0) k = i;
    }
    if (k < 0) return HV_R_BAD_ARGS;
    if (!in_range(v, KEYS[k].lo, KEYS[k].hi)) return k == 0 ? HV_R_BAD_ARGS : HV_R_OVER_LIMIT;
    hv_area_cfg_t trial = c->cfg.area[area];
    put_key(&trial, k, v);
    if (!settings_in_limits(&trial) || !settings_agree(&trial)) return HV_R_OVER_LIMIT;
    c->cfg.area[area] = trial;
    return HV_OK;
}

hv_reason_t hv_area_set_name(hv_climate_t *c, int area, const char *name)
{
    size_t n = strlen(name);
    if (area < 0 || area >= c->cfg.nareas || n < 1 || n >= HV_NAME_LEN) return HV_R_BAD_ARGS;
    for (const char *p = name; *p; p++) {
        if (*p < 0x20 || *p > 0x7e || *p == '"' || *p == '\\') return HV_R_BAD_ARGS;
    }
    memcpy(c->cfg.area[area].name, name, n + 1);
    return HV_OK;
}

hv_reason_t hv_area_load_preset(hv_climate_t *c, int area, int32_t phase)
{
    if (area < 0 || area >= c->cfg.nareas || phase < 0 || phase >= HV_PHASES) return HV_R_BAD_ARGS;
    hv_area_preset(&c->cfg.area[area], (uint8_t)phase);
    return HV_OK;
}

/* ---- running ---- */

static uint32_t min_on_s(int dev)
{
    switch (dev) {
    case HV_DEV_AC:
    case HV_DEV_DEHUMIDIFIER: return HV_COMPRESSOR_MIN_ON_S;
    case HV_DEV_HEATER: return HV_HEATER_MIN_S;
    case HV_DEV_HUMIDIFIER: return HV_WATER_DEV_MIN_S;
    case HV_DEV_EXHAUST: return HV_EXHAUST_MIN_S;
    default: return 0;
    }
}

static uint32_t min_off_s(int dev)
{
    switch (dev) {
    case HV_DEV_AC:
    case HV_DEV_DEHUMIDIFIER: return HV_COMPRESSOR_MIN_OFF_S;
    case HV_DEV_HEATER: return HV_HEATER_MIN_S;
    case HV_DEV_HUMIDIFIER: return HV_WATER_DEV_MIN_S;
    case HV_DEV_EXHAUST: return HV_EXHAUST_MIN_S;
    default: return 0;
    }
}

/* Reasons that turn a device off at once, whatever its minimum on time. */
static bool urgent_off(uint8_t why)
{
    return why == HV_WHY_TOO_HOT || why == HV_WHY_TOO_HUMID || why == HV_WHY_NO_AIR || why == HV_WHY_STOPPED ||
           why == HV_WHY_LEAK || why == HV_WHY_INTERLOCK || why == HV_WHY_AREA_OFF || why == HV_WHY_NOT_FITTED ||
           why == HV_WHY_NO_CLOCK;
}

void hv_climate_init(hv_climate_t *c, const hv_climate_cfg_t *cfg, uint32_t now_s)
{
    memset(c, 0, sizeof *c);
    c->cfg = *cfg;
    hv_climate_sanitize(&c->cfg);
    for (int a = 0; a < HV_AREAS_MAX; a++) {
        for (int d = 0; d < HV_DEVS; d++) c->rt[a].dev[d] = (hv_dev_rt_t){.on = false, .why = HV_WHY_AREA_OFF, .since_s = now_s};
    }
}

static bool lights_scheduled(const hv_area_cfg_t *a, int minute, bool *clock_missing)
{
    *clock_missing = false;
    if (a->light_min == 0) return false;
    if (a->light_min >= 1440) return true;
    if (minute < 0) {
        *clock_missing = true;
        return false;
    }
    int since_on = (minute - a->light_on_min + 1440) % 1440;
    return since_on < a->light_min;
}

/* A thermostat with a dead band: turns on past `on_at`, off back at `off_at`. */
static bool band(bool now_on, int value, int on_at, int off_at, bool rising)
{
    if (rising) return now_on ? value > off_at : value >= on_at;
    return now_on ? value < off_at : value <= on_at;
}

typedef struct { bool on; uint8_t why; } want_t;

static void area_step(hv_climate_t *c, int i, const hv_clim_snap_t *s)
{
    const hv_area_cfg_t *a = &c->cfg.area[i];
    hv_area_rt_t *rt = &c->rt[i];
    want_t w[HV_DEVS];
    for (int d = 0; d < HV_DEVS; d++) w[d] = (want_t){false, HV_WHY_AREA_OFF};

    const hv_air_reading_t *air = &s->air[i];
    rt->air_ok = air->ok && air->age_s <= HV_AIR_MAX_AGE_S;
    bool no_clock;
    rt->day = lights_scheduled(a, s->minute, &no_clock);
    rt->target_temp_c10 = rt->day ? a->day_temp_c10 : a->night_temp_c10;
    rt->target_rh = rt->day ? a->day_rh : a->night_rh;

    if (a->enabled) {
        int t = air->temp_c10, rh = air->rh_x10, T = rt->target_temp_c10, band_t = a->temp_band_c10;
        int RH = rt->target_rh * 10, band_rh = a->rh_band * 10;
        bool hot = rt->air_ok && t >= a->max_temp_c10;
        bool humid = rt->air_ok && rh >= a->max_rh * 10;

        /* Lights: the schedule, unless held off for heat. */
        if (rt->air_ok && t >= a->lights_cut_c10 && !rt->heat_cut) {
            rt->heat_cut = true;
            rt->heat_cut_s = s->now_s;
        } else if (rt->heat_cut && rt->air_ok && t < a->max_temp_c10 &&
                   s->now_s - rt->heat_cut_s >= HV_LIGHTS_CUT_HOLD_S) {
            rt->heat_cut = false;
        }
        if (no_clock) w[HV_DEV_LIGHT] = (want_t){false, HV_WHY_NO_CLOCK};
        else if (rt->heat_cut) w[HV_DEV_LIGHT] = (want_t){false, HV_WHY_TOO_HOT};
        else w[HV_DEV_LIGHT] = (want_t){rt->day, HV_WHY_SCHEDULE};

        const hv_dev_rt_t *now = rt->dev;
        /* Heater */
        if (!rt->air_ok) w[HV_DEV_HEATER] = (want_t){false, HV_WHY_NO_AIR};
        else if (s->leak) w[HV_DEV_HEATER] = (want_t){false, HV_WHY_LEAK};
        else if (s->stopped) w[HV_DEV_HEATER] = (want_t){false, HV_WHY_STOPPED};
        else if (hot) w[HV_DEV_HEATER] = (want_t){false, HV_WHY_TOO_HOT};
        else w[HV_DEV_HEATER] = (want_t){band(now[HV_DEV_HEATER].on, t, T - band_t, T, false), HV_WHY_TARGET};
        /* AC */
        if (!rt->air_ok) w[HV_DEV_AC] = (want_t){false, HV_WHY_NO_AIR};
        else if (hot) w[HV_DEV_AC] = (want_t){true, HV_WHY_TOO_HOT};
        else w[HV_DEV_AC] = (want_t){band(now[HV_DEV_AC].on, t, T + band_t, T, true), HV_WHY_TARGET};
        /* Humidifier */
        if (!rt->air_ok) w[HV_DEV_HUMIDIFIER] = (want_t){false, HV_WHY_NO_AIR};
        else if (s->leak) w[HV_DEV_HUMIDIFIER] = (want_t){false, HV_WHY_LEAK};
        else if (s->stopped) w[HV_DEV_HUMIDIFIER] = (want_t){false, HV_WHY_STOPPED};
        else if (humid) w[HV_DEV_HUMIDIFIER] = (want_t){false, HV_WHY_TOO_HUMID};
        else w[HV_DEV_HUMIDIFIER] = (want_t){band(now[HV_DEV_HUMIDIFIER].on, rh, RH - band_rh, RH, false), HV_WHY_TARGET};
        /* Dehumidifier */
        if (!rt->air_ok) w[HV_DEV_DEHUMIDIFIER] = (want_t){false, HV_WHY_NO_AIR};
        else if (humid) w[HV_DEV_DEHUMIDIFIER] = (want_t){true, HV_WHY_TOO_HUMID};
        else w[HV_DEV_DEHUMIDIFIER] = (want_t){band(now[HV_DEV_DEHUMIDIFIER].on, rh, RH + band_rh, RH, true), HV_WHY_TARGET};
        /* Exhaust: the backstop for heat and damp, the AC's and dehumidifier's
         * job where the area has them, and fresh air each hour. */
        bool has_ac = a->fitted & (1u << HV_DEV_AC), has_dehu = a->fitted & (1u << HV_DEV_DEHUMIDIFIER);
        bool ex_t = !has_ac && band(now[HV_DEV_EXHAUST].on && now[HV_DEV_EXHAUST].why == HV_WHY_TARGET, t, T + band_t, T, true);
        bool ex_rh = !has_dehu && band(now[HV_DEV_EXHAUST].on && now[HV_DEV_EXHAUST].why == HV_WHY_TARGET, rh, RH + band_rh, RH, true);
        int min_of_hour = s->minute >= 0 ? s->minute % 60 : (int)((s->now_s / 60) % 60);
        if (!rt->air_ok) w[HV_DEV_EXHAUST] = (want_t){true, HV_WHY_NO_AIR};
        else if (hot) w[HV_DEV_EXHAUST] = (want_t){true, HV_WHY_TOO_HOT};
        else if (humid) w[HV_DEV_EXHAUST] = (want_t){true, HV_WHY_TOO_HUMID};
        else if (ex_t || ex_rh) w[HV_DEV_EXHAUST] = (want_t){true, HV_WHY_TARGET};
        else w[HV_DEV_EXHAUST] = (want_t){min_of_hour < a->exhaust_min_hour, HV_WHY_FRESH_AIR};
        /* Circulation fans */
        if (!rt->air_ok) w[HV_DEV_FAN] = (want_t){true, HV_WHY_NO_AIR};
        else if (hot) w[HV_DEV_FAN] = (want_t){true, HV_WHY_TOO_HOT};
        else if (a->fan_mode == HV_FAN_WITH_LIGHTS) w[HV_DEV_FAN] = (want_t){rt->day, HV_WHY_SCHEDULE};
        else if (a->fan_mode == HV_FAN_CYCLE) {
            uint32_t period = (uint32_t)(a->fan_on_min + a->fan_off_min) * 60u;
            w[HV_DEV_FAN] = (want_t){s->now_s % period < (uint32_t)a->fan_on_min * 60u, HV_WHY_SCHEDULE};
        } else w[HV_DEV_FAN] = (want_t){true, HV_WHY_SCHEDULE};

        /* Opposites never together: cooling wins over heating (too hot is
         * the worse failure), drying wins over misting. */
        if (w[HV_DEV_AC].on && has_ac && w[HV_DEV_HEATER].on) w[HV_DEV_HEATER] = (want_t){false, HV_WHY_INTERLOCK};
        if (w[HV_DEV_DEHUMIDIFIER].on && has_dehu && w[HV_DEV_HUMIDIFIER].on) w[HV_DEV_HUMIDIFIER] = (want_t){false, HV_WHY_INTERLOCK};
    }

    for (int d = 0; d < HV_DEVS; d++) {
        if (!(a->fitted & (1u << d))) w[d] = (want_t){false, HV_WHY_NOT_FITTED};
    }
    /* Nor does one start while its opposite is still on (an AC held on by
     * its minimum on time, say): it waits. */
    if (w[HV_DEV_HEATER].on && rt->dev[HV_DEV_AC].on) w[HV_DEV_HEATER] = (want_t){false, HV_WHY_INTERLOCK};
    if (w[HV_DEV_HUMIDIFIER].on && rt->dev[HV_DEV_DEHUMIDIFIER].on) {
        w[HV_DEV_HUMIDIFIER] = (want_t){false, HV_WHY_INTERLOCK};
    }

    /* Heater before AC and humidifier before dehumidifier: an opposite
     * turned off above is off before the other one starts. */
    for (int d = 0; d < HV_DEVS; d++) {
        hv_dev_rt_t *dv = &rt->dev[d];
        uint32_t held = s->now_s - dv->since_s;
        bool turn_on = w[d].on && !dv->on, turn_off = !w[d].on && dv->on;
        /* A compressor waits for its opposite to be off first. */
        if (turn_on && ((d == HV_DEV_AC && rt->dev[HV_DEV_HEATER].on) ||
                        (d == HV_DEV_DEHUMIDIFIER && rt->dev[HV_DEV_HUMIDIFIER].on))) {
            dv->why = HV_WHY_INTERLOCK;
            continue;
        }
        if (turn_on && held < min_off_s(d)) {
            dv->why = HV_WHY_MIN_TIME;
            continue;
        }
        if (turn_off && !urgent_off(w[d].why) && held < min_on_s(d)) {
            dv->why = HV_WHY_MIN_TIME;
            continue;
        }
        if (turn_on || turn_off) dv->since_s = s->now_s;
        dv->on = w[d].on;
        dv->why = w[d].why;
    }
}

void hv_climate_step(hv_climate_t *c, const hv_clim_snap_t *s)
{
    for (int i = 0; i < c->cfg.nareas && i < HV_AREAS_MAX; i++) area_step(c, i, s);
}
